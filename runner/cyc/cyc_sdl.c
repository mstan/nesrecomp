/*
 * cyc_sdl.c - SDL2 window and audio for NESRecomp --cycle-accurate builds.
 *
 * Input is actions (cyc_input.h): each player's controller buttons and the
 * host shortcuts, every one with a keyboard and a controller binding kept in
 * config.ini (cyc_settings.h) and edited by recomp-ui's launcher. Defaults:
 *   player 1 keyboard: Z = A, X = B, Backslash = Select, Return = Start, arrows
 *   controllers: A = A, X = B, Back = Select, Start, D-pad (and the left stick)
 *   Disk: D / LB   Menu: Escape / RB   Fast-forward: Tab / RT (held)
 *   Screenshot: F12 (the picture only, screenshots/<image>_<time>.png)   Fullscreen: F11
 *
 * Disk (FDS only, cyc_disk_action.h): the first press shows a toast with the
 * drive's state; each press while it is up swaps to the next side; after it
 * times out the next press shows the state again.
 *
 * Menu (builds with recomp-ui, cyc_ui.h): recomp-ui's runtime menu. The game
 * pauses while it is open; it holds the display and audio settings, the Disk
 * Drive section (an FDS image only: the side in the drive, eject / insert,
 * the HLE options), the shortcut list and Quit.
 *
 * The toast and the menu are presentation: drawn after the picture, never
 * into cyc_frame_argb(), so screenshots, --hash-out and every comparison see
 * the machine's picture only.
 *
 * Dev builds (NESRECOMP_DEV_UI, CYC_DEV_UI) add the drive bar under the
 * picture and the dev keys: F1 eject / insert the selected side, F3 select
 * the next side (drive empty), F4 drive bar on/off, F2 recompiled code /
 * interpreter (live; both produce the same machine), F6 + n the HLE axis n of
 * nes_fds_hle_axes() (F6 auto swap, F7 fast load, ...), and the coverage in
 * the title bar. Production builds have none of them.
 *
 * Fast load: while the drive is loading (cyc_fds_hle_loading), frames run back
 * to back without pacing and without audio, and the window shows the newest
 * one about every 1/60 s. The machine runs the same frames either way.
 *
 * The picture: the game's own (cyc_host_extras.h present), else the engine's
 * (cyc_render.h): the machine's 256x240 frame, or a game compositor's at the
 * width cyc_video.h settles on. A width change (a new mode, or Fit following a
 * window resize) is applied after the present and before the next picture.
 *
 * Save states (cyc_state.h): the save-state browser (F7), rewind (F8) and the
 * menu's rows; TCP save_state / load_state take any path.
 */
#ifndef SDL_MAIN_HANDLED
#define SDL_MAIN_HANDLED
#endif
#include <SDL.h>

#include "cyc_affinity.h"
#include "cyc_chat.h"
#include "cyc_core.h"
#include "cyc_disk_action.h"
#include "cyc_fds_bios.h"
#include "cyc_frame_pacing.h"
#include "cyc_frame_wait.h"
#include "cyc_host.h"
#include "cyc_diagnostics.h"
#include "cyc_host_extras.h"
#include "cyc_hooks.h"
#include "cyc_input.h"
#include "cyc_mod.h"
#include "cyc_cheat.h"
#include "cyc_overlay.h"
#include "cyc_replay.h"
#include "cyc_recomp.h"
#include "cyc_render.h"
#include "cyc_run.h"
#include "cyc_session.h"
#include "cyc_settings.h"
#include "cyc_interpolation.h"
#include "cyc_shader.h"
#ifdef NESRECOMP_CYCLE_HDPACK
#include "cyc_hdpack.h"
#include "cyc_hd_gpu.h"
#include "hdpack.h"
#endif
#include "cyc_ring.h"
#include "cyc_state.h"
#ifdef NESRECOMP_NET
#include "cyc_net.h"
#endif
#include "cyc_tcp.h"
#include "cyc_video.h"
#include "cyc_window_geometry.h"
#include "recomp_audio.h"
#include "retro_presentation/png.h"
#include "retro_presentation/sdl2.h"
#include "../../common/nes_cart.h"
#include "../../common/nes_fds.h"
#ifdef CYC_WITH_RECOMP_UI
#include "cyc_ui.h"
#include "cyc_state_ui.h"
#include "recomp_runtime_ui.h"
#include "recomp_launcher.h"
#ifdef RECOMP_LAUNCHER_HAS_CAMERA_ZOOM
#include "recomp_camera.h"
#endif
#endif

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include "cyc_user_path.h"
#ifdef _WIN32
#include <direct.h>
#define make_dir(p) _mkdir(p)
#else
#include <sys/stat.h>
#define make_dir(p) mkdir((p), 0755)
#endif

#define AUDIO_RATE 48000
#define BAR_ROWS   15     /* logical rows under the 240 of the picture (dev builds) */

/* ---- options and settings ---- */

static CycSettings s_set;
static bool s_zapper_override, s_zapper_release;
/* The mouse aim in picture columns/rows (-1: outside the picture), so the
 * crosshair follows it over a wide compositor's margins, where the Zapper
 * itself aims off the console's screen and sees no light. */
static int  s_aim_x = -1, s_aim_y = -1;
static char        s_set_path[1024];
static bool        s_fds;
static const CycHostExtras *s_extras;
static const char *s_present_out;
static long        s_present_every;
static long        s_exit_after = -1;
static const char *s_vpad_path;
static const char *s_mods_root;
#if NESRECOMP_DEBUG_TCP
static int         s_tcp_port;
static int         s_key_hold[SDL_NUM_SCANCODES];   /* host loops a TCP-held key stays down */
#endif
static bool        s_hidden;
static bool        s_uncapped; /* measurement pacing only; render and audio still run */
static bool        s_pause_unfocused;
/* Native review controls freeze simulation without opening any menu. Host
 * delivery and pending step replies are not part of a guest snapshot. */
static bool        s_review_paused;
static long        s_review_steps;
#if NESRECOMP_DEBUG_TCP
static int         s_review_step_id = -1;
#endif
static bool        s_fullscreen_chord; /* consume Enter until released, even if Alt comes up first */
static char        s_image[1024];                   /* the image running (the save state slot's name) */
bool cyc_sdl_force_launcher;
#ifdef NESRECOMP_NET
void cyc_sdl_net_name_store(const char *name) {
    snprintf(s_set.netplay_player_name,sizeof s_set.netplay_player_name,"%s",name&&*name?name:"Player");
}
int cyc_sdl_net_name_load(char *out,size_t cap) {
    snprintf(out,cap,"%s",s_set.netplay_player_name);return s_set.netplay_player_name[0]!=0;
}
#endif

static char        s_state_variant[16];             /* another cartridge on the same image: its slot */
void cyc_sdl_state_variant(const char *suffix) { snprintf(s_state_variant, sizeof(s_state_variant), "%s", suffix); }
void cyc_sdl_image_path(const char *path) { snprintf(s_image, sizeof(s_image), "%s", path ? path : ""); }

void cyc_sdl_option(const char *name, const char *value)
{
    if (!strcmp(name, "--virtual-pad")) s_vpad_path = value;
    else if (!strcmp(name, "--mods-root")) s_mods_root = value;
    else if (!strcmp(name, "--exit-after")) s_exit_after = atol(value);
    else if (!strcmp(name, "--config")) snprintf(s_set_path, sizeof(s_set_path), "%s", value);
#if NESRECOMP_DEBUG_TCP
    else if (!strcmp(name, "--tcp")) s_tcp_port = atoi(value);
#endif
    else if (!strcmp(name, "--hidden")) s_hidden = true;
    else if (!strcmp(name, "--uncapped")) s_uncapped = true;
    else if (!strcmp(name, "--pause-unfocused")) s_pause_unfocused = true;
    else if (!strcmp(name, "--paused")) s_review_paused = true;
}

void cyc_sdl_present_out(const char *path, long every)
{
    s_present_out = path;
    s_present_every = every;
}

static void game_load(void *ctx, const char *key, const char *value)
{
    (void)ctx;
    if (s_extras && s_extras->load_setting) s_extras->load_setting(s_extras->ctx, key, value);
}
static void game_save(void *ctx, FILE *f)
{
    (void)ctx;
    if (s_extras && s_extras->save_settings) s_extras->save_settings(s_extras->ctx, f);
}
static const CycSettingsGame GAME_KEYS = { NULL, game_load, game_save };

static void save_settings(void)
{
    if (!s_set_path[0]) return;
    if (!cyc_settings_save(&s_set, s_set_path, &GAME_KEYS))
        fprintf(stderr, "cannot write the settings file %s\n", s_set_path);
}

/* A disk image, from the compiled program or the file itself. */
static bool looks_fds(const char *path)
{
    return cyc_native_fds_bios_crc32 || cyc_fds_image_file(path);
}

/* <exe dir>/<name>: the directory config.ini is in. */
static void exe_path(char *out, size_t n, const char *name)
{
    snprintf(out, n, "%s", cyc_settings_default_path());
    char *cut = strrchr(out, '/'), *bcut = strrchr(out, '\\');
    if (bcut > cut) cut = bcut;
    if (cut) snprintf(cut + 1, n - (size_t)(cut + 1 - out), "%s", name);
    else snprintf(out, n, "%s", name);
}

int cyc_sdl_prelaunch(const char **rom_path, const char *cli_bios, NesFdsHleAsk *saved_hle,
                      const char **saved_bios)
{
    s_extras = cyc_session_extras();
    if (!s_set_path[0]) snprintf(s_set_path, sizeof(s_set_path), "%s", cyc_settings_default_path());
    cyc_settings_default(&s_set);
    if (s_extras) cyc_bindings_profile(&s_set.bind, s_extras->input_profile);
    bool had_config = cyc_settings_load(&s_set, s_set_path, stderr, &GAME_KEYS);
    if (s_extras) cyc_settings_profile(&s_set, s_extras->input_profile);
    /* Preserve legacy Zapper choices without modifying the old keybind file. */
    CycSettings legacy;
    cyc_settings_default(&legacy);
    char legacy_path[1100];
    exe_path(legacy_path, sizeof(legacy_path), "keybinds.ini");
    if (cyc_settings_load(&legacy, legacy_path, NULL, NULL)) {
        if (!(s_set.zapper_keys & 1) && (legacy.zapper_keys & 1)) s_set.zapper_mouse = legacy.zapper_mouse;
        if (!(s_set.zapper_keys & 2) && (legacy.zapper_keys & 2)) s_set.zapper_crosshair = legacy.zapper_crosshair;
    }
    if (!had_config) save_settings();
#ifdef CYC_WITH_RECOMP_UI
    /* Restore before deciding whether to show the launcher. An explicit
     * command-line image always wins over the remembered player selection. */
    static char remembered_rom[1100];
    if((!*rom_path || !**rom_path) && cyc_ui_cached_rom(s_set_path,remembered_rom,sizeof remembered_rom))
        *rom_path=remembered_rom;
#endif
    s_fds = looks_fds(*rom_path);
    /* Explicit catalogs use the same path in the launcher and direct SDL QA.
     * Otherwise retain the catalog beside the executable. */
    char mods[1100], err[600];
    if(s_mods_root) {
        if(snprintf(mods,sizeof mods,"%s",s_mods_root)>=(int)sizeof mods) {
            fprintf(stderr,"Mods catalog path is too long\n");return 2;
        }
    } else exe_path(mods, sizeof(mods), "mods");
    if (!cyc_session_mods_init(mods, err, sizeof(err))) {
        fprintf(stderr, "%s\n", err);
        cyc_sdl_error_box("Mods", err);
        return 2;
    }
#ifdef CYC_WITH_RECOMP_UI
    const char *no = getenv("NESRECOMP_NO_LAUNCHER");
    extern bool cyc_sdl_force_launcher;
    if (cyc_sdl_force_launcher || (!(no && *no && *no != '0') && !s_set.skip_launcher)) {
        cyc_sdl_force_launcher=false;
        /* The launcher's BIOS state runs the host's own lookup (cyc_fds_bios.h);
         * its pick comes back in s_set.fds_bios. PLAY commits the Mods
         * screen's selection (the provider's commit) before it returns. */
        const CycFdsBiosLookup bios = { cli_bios, NULL, NULL, cyc_native_fds_bios_crc32 };
        int r = cyc_ui_launcher(&s_set, s_set_path, s_extras, rom_path, s_fds, &bios, cyc_session_mods_provider());
        cyc_diagnostics_note("launcher handoff result=%d", r);
        save_settings();
        if (r != 0) return r;
        s_fds = looks_fds(*rom_path);
    } else cyc_ui_launcher_skipped(&s_set, s_set_path, s_extras, rom_path, s_fds, cyc_session_mods_provider());
#else
    (void)cli_bios;
#endif
    SDL_version linked; SDL_GetVersion(&linked);
    cyc_diagnostics_note("settings scale=%d fullscreen=%d integer=%d linear=%d audio=%d volume=%d skip_launcher=%d view=%d SDL=%u.%u.%u platform=%s",
        s_set.window_scale, s_set.fullscreen, s_set.integer_scale, s_set.sharp_filter ? 2 : s_set.linear_filter,
        s_set.audio_enabled, s_set.volume, s_set.skip_launcher, s_set.view_mode,
        linked.major, linked.minor, linked.patch, SDL_GetPlatform());
    if (s_extras && s_extras->set_view_mode && s_set.view_mode) s_extras->set_view_mode(s_extras->ctx, s_set.view_mode);
    *saved_hle = s_set.fds_hle;
    *saved_bios = s_set.fds_bios[0] ? s_set.fds_bios : NULL;
#if defined(NESRECOMP_CYCLE_HDPACK) && !defined(NESRECOMP_CYCLE_HDPACK_MODS)
    cyc_hdpack_config(s_set.hdpack_enabled,s_set.hdpack_dir);
#endif
    return 0;
}

bool cyc_sdl_error_box(const char *title, const char *text)
{
    cyc_diagnostics_note("error title=%s text=%s", title, text);
    /* Never on a hidden or offscreen window (the native box would still reach
     * the desktop). */
    const char *drv = getenv("SDL_VIDEODRIVER");
    if (s_hidden || (drv && (!strcmp(drv, "dummy") || !strcmp(drv, "offscreen")))) return false;
    /* SDL_ShowSimpleMessageBox needs no SDL_Init. */
    return SDL_ShowSimpleMessageBox(SDL_MESSAGEBOX_ERROR, title, text, NULL) == 0;
}

/* ---- the window ---- */

static SDL_Window   *s_win;
static SDL_Renderer *s_ren;
/* The picture's texture: recomp-presentation-core's SDL2 backend owns its
 * upload and the sharp-bilinear pass; this host keeps the renderer, the
 * logical size, clear and present. */
static RpSdl2       *s_pres;
static bool          s_tex_ok;
static int           s_tex_w, s_tex_h;
static bool          s_bar;          /* dev builds: the drive bar */
static long          s_frames_done;
static bool          s_running = true;
static bool          s_have_menu;
/* Audio output. The machine produces PCM at s_audio_rate (the title's
 * audio_rate or AUDIO_RATE, fixed for the session); the device plays at its own
 * rate and clock. recomp-audio-core's clock-domain bridge sits between them:
 * the frame loop pushes each heard frame's PCM, the device callback pulls, and
 * the bridge resamples while nudging the ratio to hold its fill near the
 * target, so the two clocks never drift apart. Every touch of the bridge
 * holds the device lock (the callback runs with it held). */
static SDL_AudioDeviceID s_audio_dev;
static int s_audio_rate;
static int s_audio_device_rate;
static recomp_audio *s_audio_bridge;
static int         s_audio_channels = 1;            /* two for an HD pack with stereo music */
/* Under the device lock: the bridge holds PCM pushed since its last reset,
 * when the newest push was, and how many unplanned stalls were faded out. */
static bool s_audio_fed;
static Uint64 s_audio_last_push;
static uint64_t s_audio_stall_silences;
static rab_stats s_audio_past;   /* counters of the bridge's runs before its last reset */
static CycShader *s_shader;
static bool s_shader_tried;
#ifdef NESRECOMP_CYCLE_HDPACK
static CycHdGpu *s_hd_gpu;
static bool s_hd_gpu_tried,s_gpu_picture;
#endif

/* An unplanned stall (netplay waiting for its peer, a window being dragged, a
 * long hitch): the bridge covers a short one by looping its newest audio. Past
 * this long without a push, the callback fades that block out and the device
 * plays silence, as the old queue simply ran dry. */
#define AUDIO_STALL_MS 100

/* Device lock held. Empty the bridge; keep its counters. */
static void audio_reset_locked(void)
{
    rab_stats s;
    recomp_audio_stats(s_audio_bridge, &s);
    s_audio_past.pushed_frames += s.pushed_frames;
    s_audio_past.pulled_frames += s.pulled_frames;
    s_audio_past.underrun_events += s.underrun_events;
    s_audio_past.overflow_drops += s.overflow_drops;
    s_audio_past.stretch_frames += s.stretch_frames;
    s_audio_past.stretch_events += s.stretch_events;
    recomp_audio_reset(s_audio_bridge);
    s_audio_fed = false;
}

static void SDLCALL audio_callback(void *user, Uint8 *stream, int bytes)
{
    (void)user;
    int16_t *out = (int16_t *)stream;
    const int channels = s_audio_channels, frames = bytes / (int)sizeof(int16_t) / channels;
    if (!s_audio_bridge || !s_audio_fed) {
        memset(stream, 0, (size_t)bytes);
        return;
    }
    recomp_audio_pull(s_audio_bridge, out, frames);
    if (SDL_GetPerformanceCounter() - s_audio_last_push >
        SDL_GetPerformanceFrequency() * AUDIO_STALL_MS / 1000) {
        for (int i = 0; i < frames * channels; ++i)
            out[i] = (int16_t)((int32_t)out[i] * (frames - 1 - i / channels) / frames);
        audio_reset_locked();
        s_audio_stall_silences++;
    }
}

/* One heard block of n PCM frames, volume applied, to the device. */
static void audio_push(const int16_t *pcm, size_t n)
{
    SDL_LockAudioDevice(s_audio_dev);
    recomp_audio_push(s_audio_bridge, pcm, (int)n);
    s_audio_fed = true;
    s_audio_last_push = SDL_GetPerformanceCounter();
    SDL_UnlockAudioDevice(s_audio_dev);
}

/* Silence at once (menu, pause, fast forward, an unfocused window, sound off, a
 * loaded state): everything the bridge holds is dropped, the device plays
 * silence, and the next push starts from an empty bridge, so nothing produced
 * before this point is ever heard (releasing fast forward plays only new audio). */
static void audio_silence(void)
{
    if (!s_audio_dev || !s_audio_bridge) return;
    SDL_LockAudioDevice(s_audio_dev);
    if (s_audio_fed) audio_reset_locked();
    SDL_UnlockAudioDevice(s_audio_dev);
}

/* Counters since the device opened (recomp_audio_stats), the current fill. */
static double audio_observe(rab_stats *total, bool *fed, uint64_t *stall_silences)
{
    memset(total, 0, sizeof(*total));
    *fed = false;
    *stall_silences = 0;
    if (!s_audio_dev || !s_audio_bridge) return 0;
    SDL_LockAudioDevice(s_audio_dev);
    rab_stats s;
    recomp_audio_stats(s_audio_bridge, &s);
    const double fill = recomp_audio_fill_ms(s_audio_bridge);
    *total = s_audio_past;
    total->pushed_frames += s.pushed_frames;
    total->pulled_frames += s.pulled_frames;
    total->underrun_events += s.underrun_events;
    total->overflow_drops += s.overflow_drops;
    total->stretch_frames += s.stretch_frames;
    total->stretch_events += s.stretch_events;
    total->last_fill_ms = s.last_fill_ms;
    total->last_correction = s.last_correction;
    *fed = s_audio_fed;
    *stall_silences = s_audio_stall_silences;
    SDL_UnlockAudioDevice(s_audio_dev);
    return fill;
}

/* VSync belongs to presentation. The guest retains its own deadline, and
 * fast-forward / measurement must be able to turn blocking presents off.
 * Older SDL builds and drivers without that control retain unsynced output. */
static bool s_vsync_supported, s_vsync_active;

static bool renderer_vsync(bool enabled)
{
    if (enabled == s_vsync_active) return true;
#if SDL_VERSION_ATLEAST(2, 0, 18)
    if (s_vsync_supported && SDL_RenderSetVSync(s_ren, enabled ? 1 : 0) == 0) {
        s_vsync_active = enabled;
        return true;
    }
#endif
    return false;
}

static bool create_renderer(void)
{
    s_vsync_supported = s_vsync_active = false;
    int preferred=-1;
    bool prefer_gl = cyc_shader_available() && s_set.shader_path[0];
#ifdef NESRECOMP_CYCLE_HDPACK
    /* A configured pack can publish source jobs directly to this backend.
     * Explicit driver selection and unsupported hosts retain their renderer. */
    prefer_gl = prefer_gl || hdpack_active();
#endif
    if(prefer_gl && !getenv("SDL_RENDER_DRIVER")) {
        for(int i=0;i<SDL_GetNumRenderDrivers();++i){SDL_RendererInfo info={0};
            if(!SDL_GetRenderDriverInfo(i,&info) && !strcmp(info.name,"opengl")){preferred=i;break;}}
    }
    s_ren = s_win ? SDL_CreateRenderer(s_win, preferred, SDL_RENDERER_ACCELERATED) : NULL;
    if(s_win && !s_ren && preferred>=0)s_ren=SDL_CreateRenderer(s_win,-1,SDL_RENDERER_ACCELERATED);
    /* offscreen / headless video drivers have no accelerated renderer */
    if (s_win && !s_ren) s_ren = SDL_CreateRenderer(s_win, -1, SDL_RENDERER_SOFTWARE);
    if (!s_ren) return false;
#if SDL_VERSION_ATLEAST(2, 0, 18)
    if (s_set.vsync && SDL_RenderSetVSync(s_ren, 1) == 0) {
        /* Verify both directions before creating textures or the runtime UI.
         * A backend that cannot disable blocking must not cap fast-forward. */
        if (SDL_RenderSetVSync(s_ren, 0) == 0) {
            s_vsync_supported = true;
        } else {
            SDL_DestroyRenderer(s_ren);
            s_ren = SDL_CreateRenderer(s_win, -1, SDL_RENDERER_ACCELERATED);
            if (!s_ren) s_ren = SDL_CreateRenderer(s_win, -1, SDL_RENDERER_SOFTWARE);
        }
    }
#endif
    if (s_ren) renderer_vsync(s_set.vsync && !s_uncapped);
    return s_ren != NULL;
}

/* Whether the live renderer actually syncs (a driver may take the flag and
 * ignore it; GetRendererInfo reports what it honored). */
static bool renderer_synced(void)
{
    SDL_RendererInfo info;
    return s_ren && SDL_GetRendererInfo(s_ren, &info) == 0 && (info.flags & SDL_RENDERER_PRESENTVSYNC) != 0;
}

static uint64_t now_ms(void) { return SDL_GetTicks64(); }
static long     frames_done(void) { return s_frames_done; }
static void     request_quit(void) { s_running = false; }

/* Whether the last picture() came from cyc_render_present (the native frame or
 * a game compositor's), whose native origin cyc_render_native_origin knows. */
static bool s_picture_rendered;

static const uint32_t *picture(int *w, int *h)
{
    s_picture_rendered = false;
#ifdef NESRECOMP_CYCLE_HDPACK_MODS
    const uint32_t *hd = cyc_hdpack_mod_present(w, h);
    if (hd) return hd;
#endif
    if (s_extras && s_extras->present) {
        const uint32_t *p = s_extras->present(s_extras->ctx, w, h);
        if (p && *w > 0 && *h > 0 && *w <= CYC_PRESENT_MAX_DIMENSION && *h <= CYC_PRESENT_MAX_DIMENSION) return p;
    }
    s_picture_rendered = true;
    return cyc_render_present(w, h);
}

#ifdef CYC_WITH_RECOMP_UI
static const uint32_t *state_picture(int *w,int *h)
{
#ifdef NESRECOMP_CYCLE_HDPACK
    if(hdpack_active()){
        *w=256;*h=240;
        return cyc_hdpack_thumbnail(cyc_frame_argb());
    }
#endif
    return picture(w,h);
}
#endif

/* ---- save states: one slot beside the executable ---- */

static char s_note_title[64], s_note_body[128];
static uint64_t s_note_until;

static void note(const char *title, const char *body)
{
    snprintf(s_note_title, sizeof(s_note_title), "%s", title);
    snprintf(s_note_body, sizeof(s_note_body), "%s", body ? body : "");
    s_note_until = SDL_GetTicks64() + 2500;
    printf("[cyc state] f=%ld %s%s%s\n", s_frames_done, title, body && *body ? ": " : "", body ? body : "");
    fflush(stdout);
    cyc_diagnostics_note("[input] f=%ld %s%s%s", s_frames_done, title, body && *body ? ": " : "", body ? body : "");
}

static void state_slot(char *out, size_t n)
{
    char stem[512];
    const char *base = s_image, *s1 = strrchr(s_image, '/'), *s2 = strrchr(s_image, '\\');
    if (s1 && s1 + 1 > base) base = s1 + 1;
    if (s2 && s2 + 1 > base) base = s2 + 1;
    snprintf(stem, sizeof(stem), "%s", *base ? base : "game");
    char *dot = strrchr(stem, '.');
    if (dot && dot != stem) *dot = 0;
    char dir[1100];
    if (!cyc_user_path(dir, sizeof(dir), "saves")) exe_path(dir, sizeof(dir), "saves");
    make_dir(dir);
    snprintf(out, n, "%s/%s%s.%s", dir, stem, s_state_variant, s_fds ? "state" : "cycstate");
}

static bool save_state_to(const char *path, char *err, size_t n)
{
#ifdef NESRECOMP_NET
    if(nes_netplay_active()){snprintf(err,n,"Save states are unavailable during online play");return false;}
#endif
    return cyc_state_save_file(path, err, n);
}

static bool load_state_from(const char *path, char *err, size_t n)
{
#ifdef NESRECOMP_NET
    if(nes_netplay_active()){snprintf(err,n,"Load state is unavailable during online play");return false;}
#endif
    if (!cyc_state_load_file(path, err, n)) return false;
    s_frames_done = (long)cyc_ring_frame;
    cyc_session_state_loaded();
#ifdef CYC_WITH_RECOMP_UI
    cyc_state_ui_reset();
#endif
    audio_silence();
    return true;
}

static bool states_available(void)
{
#ifdef NESRECOMP_NET
    return !nes_netplay_active();
#else
    return true;
#endif
}

static bool restore_state_blob(const uint8_t *data, size_t len, char *err, size_t cap)
{
    if (!states_available()) { snprintf(err, cap, "State loading is unavailable during online play"); return false; }
    if (!cyc_state_load(data, len, err, cap)) return false;
    s_frames_done = (long)cyc_ring_frame;
    cyc_session_state_loaded();
    audio_silence();
    return true;
}

#ifdef CYC_WITH_RECOMP_UI
static void state_mods_changed(void)
{
    cyc_state_ui_reset();
    cyc_session_mods_reapply();
}
#endif

static bool save_state_slot(void)
{
    char path[1200], err[256];
    state_slot(path, sizeof(path));
    bool ok = save_state_to(path, err, sizeof(err));
    note(ok ? "STATE SAVED" : "STATE NOT SAVED", ok ? NULL : err);
    return ok;
}

static bool load_state_slot(void)
{
    char path[1200], err[256];
    state_slot(path, sizeof(path));
    bool ok = load_state_from(path, err, sizeof(err));
    note(ok ? "STATE LOADED" : "STATE NOT LOADED", ok ? NULL : err);
    return ok;
}

static int logical_h(void) { return s_tex_h + (s_bar ? BAR_ROWS : 0); }

/* The picture texture's own sampling: Linear smooths it; Nearest and Sharp
 * sample whole pixels (Sharp smooths only after its whole-pixel prescale). */
static int picture_linear(void) { return s_set.linear_filter && !s_set.sharp_filter; }

static void apply_picture_scale(void)
{
    int ow = 0, oh = 0;
    SDL_GetRendererOutputSize(s_ren, &ow, &oh);
    /* Integer scaling cannot fit a picture larger than the drawable. SDL2's
     * accelerated renderer can produce a black frame with that negative
     * viewport. Fit fractionally until the window is large enough, keeping
     * the player's integer-scaling preference for subsequent enlargement. */
    SDL_bool integer = s_set.integer_scale && ow >= s_tex_w && oh >= logical_h()
                     ? SDL_TRUE : SDL_FALSE;
    if (SDL_RenderGetIntegerScale(s_ren) != integer)
        SDL_RenderSetIntegerScale(s_ren, integer);
}

/* The windowed size: the picture times the window scale, but no larger than
 * the usable area of the window's display (a game presenting a large
 * picture, such as one drawn at several times the NES resolution for smooth
 * motion, would otherwise open a window wider than the monitor). Within that
 * area the largest whole multiple that fits, else the picture's own size. */
static void window_size(int display, int *w, int *h)
{
    int pw = s_tex_w, ph = logical_h(), scale = s_set.window_scale;
    *w = pw * scale;
    *h = ph * scale;
    SDL_Rect area;
    if (display < 0 || SDL_GetDisplayUsableBounds(display, &area) != 0 || area.w <= 0 || area.h <= 0) return;
    area.h -= 48;                               /* the title bar */
    while (scale > 1 && (pw * scale > area.w || ph * scale > area.h)) --scale;
    *w = pw * scale;
    *h = ph * scale;
    if (*w > area.w || *h > area.h) {           /* even 1x is too large: fit, keeping the shape */
        double f = (double)area.w / *w < (double)area.h / *h ? (double)area.w / *w : (double)area.h / *h;
        *w = (int)(*w * f);
        *h = (int)(*h * f);
    }
}

static int s_window_w, s_window_h;              /* the windowed size last asked for */

static void apply_settings(void)
{
    CycAudioSynthesis synthesis = s_set.audio_synthesis == 1
        ? CYC_AUDIO_SYNTH_BAND_LIMITED : CYC_AUDIO_SYNTH_LEGACY;
    if (cyc_audio_synthesis() != synthesis) {
        cyc_set_audio_synthesis(synthesis);
        if (s_audio_dev && s_audio_rate) {
            cyc_audio_enable(s_audio_rate);
            audio_silence();
        }
    }
    if (!s_win) return;
    Uint32 fs = s_set.fullscreen == 1 ? SDL_WINDOW_FULLSCREEN_DESKTOP : s_set.fullscreen == 2 ? SDL_WINDOW_FULLSCREEN : 0;
    bool fs_changed = (SDL_GetWindowFlags(s_win) & (SDL_WINDOW_FULLSCREEN | SDL_WINDOW_FULLSCREEN_DESKTOP)) != fs;
    if (fs_changed)
        SDL_SetWindowFullscreen(s_win, fs);
    if (!fs) {
        /* Resize only when the wanted size changes (window scale, picture
         * size) or the window leaves fullscreen. Every menu change applies
         * the settings; resizing then would fight a window the player or
         * the compositor maximized or tiled (on Wayland the game would
         * then draw into a corner of the larger window). */
        int ww, wh;
        window_size(SDL_GetWindowDisplayIndex(s_win), &ww, &wh);
        if (fs_changed || ww != s_window_w || wh != s_window_h) {
            SDL_SetWindowSize(s_win, ww, wh);
            s_window_w = ww;
            s_window_h = wh;
        }
    }
    SDL_RenderSetLogicalSize(s_ren, s_tex_w, logical_h());
    apply_picture_scale();
    rp_sdl2_set_linear(s_pres, picture_linear());
}

static bool ensure_texture(int w, int h)
{
    if (s_pres && s_tex_ok && w == s_tex_w && h == s_tex_h) return true;
    if (s_pres) s_tex_ok = rp_sdl2_resize(s_pres, w, h) != 0;
    else s_tex_ok = (s_pres = rp_sdl2_create(s_ren, SDL_PIXELFORMAT_ARGB8888, w, h, picture_linear())) != NULL;
    s_tex_w = w;
    s_tex_h = h;
    SDL_RenderSetLogicalSize(s_ren, s_tex_w, logical_h());
    apply_picture_scale();
    return s_tex_ok;
}

/* Sharp: recomp-presentation-core's prescale factor (layout.hpp
 * compute_sharp_prescale_factor) for SDL's logical-size layout: the largest
 * whole multiple of the picture inside its drawn size, then a linear finish.
 * None when integer scaling already gives whole pixels or the picture is
 * drawn at less than twice its size (nearest then). */
static int sharp_factor(void)
{
    if (!s_set.sharp_filter || SDL_RenderGetIntegerScale(s_ren)) return 0;
    float sx = 0, sy = 0;
    SDL_RenderGetScale(s_ren, &sx, &sy);
    const int f = (int)(sx < sy ? sx : sy);
    return f >= 2 ? f : 0;
}

/* ---- controllers ---- */

static SDL_GameController *s_pads[CYC_INPUT_MAX_PADS];
static char s_pad_guid[CYC_INPUT_MAX_PADS][40];
static int  s_pad_count;

static void open_pads(void)
{
    for (int i = 0; i < s_pad_count; ++i) SDL_GameControllerClose(s_pads[i]);
    s_pad_count = 0;
    for (int i = 0; i < SDL_NumJoysticks() && s_pad_count < CYC_INPUT_MAX_PADS; ++i) {
        if (!SDL_IsGameController(i)) continue;
        SDL_GameController *c = SDL_GameControllerOpen(i);
        if (!c) continue;
        SDL_JoystickGetGUIDString(SDL_JoystickGetGUID(SDL_GameControllerGetJoystick(c)), s_pad_guid[s_pad_count],
                                  sizeof(s_pad_guid[0]));
        printf("[cyc input] controller %d: %s (%s)\n", s_pad_count, SDL_GameControllerName(c), s_pad_guid[s_pad_count]);
        s_pads[s_pad_count++] = c;
    }
    fflush(stdout);
}

static void read_frame(CycInputFrame *f)
{
    memset(f, 0, sizeof(*f));
    int n = 0;
    const Uint8 *real = SDL_GetKeyboardState(&n);
    /* the TCP server's held keys are down too (cyc_tcp.h `key`) */
    static uint8_t keys[SDL_NUM_SCANCODES];
    for (int i = 0; i < SDL_NUM_SCANCODES; ++i) {
        keys[i] = (uint8_t)(i < n && real[i]);
#if NESRECOMP_DEBUG_TCP
        keys[i] |= s_key_hold[i] > 0;
#endif
    }
    bool alt=keys[SDL_SCANCODE_LALT] || keys[SDL_SCANCODE_RALT];
    bool enter=keys[SDL_SCANCODE_RETURN] || keys[SDL_SCANCODE_KP_ENTER];
    if(!enter)s_fullscreen_chord=false;
    else if(alt)s_fullscreen_chord=true;
    if(s_fullscreen_chord && !alt)
        keys[SDL_SCANCODE_RETURN]=keys[SDL_SCANCODE_KP_ENTER]=0;
    f->keys = keys;
    f->key_count = SDL_NUM_SCANCODES;
    f->pad_count = s_pad_count;
    for (int i = 0; i < s_pad_count; ++i) {
        for (int b = 0; b < SDL_CONTROLLER_BUTTON_MAX; ++b)
            if (SDL_GameControllerGetButton(s_pads[i], (SDL_GameControllerButton)b)) f->pad_buttons[i] |= 1u << b;
        for (int a = 0; a < SDL_CONTROLLER_AXIS_MAX; ++a)
            f->pad_axes[i][a] = SDL_GameControllerGetAxis(s_pads[i], (SDL_GameControllerAxis)a);
        f->pad_guid[i] = s_pad_guid[i];
    }
}

/* ---- --virtual-pad: an SDL virtual game controller on a schedule ---- */

typedef struct { long frame; uint32_t buttons; int16_t axes[SDL_CONTROLLER_AXIS_MAX]; } VpadStep;
static VpadStep     *s_vpad;
static int           s_vpad_count, s_vpad_next;
static SDL_Joystick *s_vpad_joy;

static bool vpad_load(const char *path)
{
    FILE *f = fopen(path, "r");
    if (!f) { fprintf(stderr, "cannot read %s\n", path); return false; }
    char line[256];
    int cap = 0;
    while (fgets(line, sizeof(line), f)) {
        char *p = line;
        while (*p == ' ' || *p == '\t') ++p;
        if (*p == '#' || *p == '\n' || *p == '\r' || !*p) continue;
        char *end;
        long frame = strtol(p, &end, 10);
        if (end == p) continue;
        VpadStep st;
        memset(&st, 0, sizeof(st));
        st.frame = frame;
        for (char *tok = strtok(end, " \t\r\n"); tok; tok = strtok(NULL, " \t\r\n")) {
            if (!strcmp(tok, "-")) break;
            int v;
            if (!cyc_pad_parse(tok, &v)) { fprintf(stderr, "%s: unknown controller input %s\n", path, tok); fclose(f); return false; }
            if (CYC_PAD_IS_BUTTON(v)) st.buttons |= 1u << (v - 1);
            else if (CYC_PAD_IS_COMBO(v)) st.buttons |= (uint32_t)(v - 1000);
            else if (CYC_PAD_IS_AXIS(v)) st.axes[(v - 100) / 2] = ((v - 100) & 1) ? 32767 : -32768;
        }
        if (s_vpad_count == cap) {
            cap = cap ? cap * 2 : 32;
            s_vpad = (VpadStep *)realloc(s_vpad, sizeof(VpadStep) * (size_t)cap);
        }
        s_vpad[s_vpad_count++] = st;
    }
    fclose(f);
    return true;
}

static bool vpad_attach(void)
{
    SDL_VirtualJoystickDesc desc;
    SDL_zero(desc);
    desc.version = SDL_VIRTUAL_JOYSTICK_DESC_VERSION;
    desc.type = SDL_JOYSTICK_TYPE_GAMECONTROLLER;
    desc.naxes = SDL_CONTROLLER_AXIS_MAX;
    desc.nbuttons = SDL_CONTROLLER_BUTTON_MAX;
    desc.name = "NESRecomp virtual controller";
    int index = SDL_JoystickAttachVirtualEx(&desc);
    if (index < 0 || !(s_vpad_joy = SDL_JoystickOpen(index))) {
        fprintf(stderr, "virtual controller: %s\n", SDL_GetError());
        return false;
    }
    printf("[cyc input] virtual controller attached (%d steps)\n", s_vpad_count);
    return true;
}

static void vpad_tick(long frame)
{
    if (!s_vpad_joy) return;
    bool changed = false;
    while (s_vpad_next < s_vpad_count && s_vpad[s_vpad_next].frame <= frame) {
        const VpadStep *st = &s_vpad[s_vpad_next++];
        for (int b = 0; b < SDL_CONTROLLER_BUTTON_MAX; ++b)
            SDL_JoystickSetVirtualButton(s_vpad_joy, b, (st->buttons >> b) & 1);
        for (int a = 0; a < SDL_CONTROLLER_AXIS_MAX; ++a) SDL_JoystickSetVirtualAxis(s_vpad_joy, a, st->axes[a]);
        changed = true;
    }
    if (changed) {
        printf("[cyc input] f=%ld virtual controller step %d\n", frame, s_vpad_next);
        fflush(stdout);
    }
}

/* ---- the TCP debug server (cyc_tcp.h): every window check without a desktop ----
 *
 * Input goes in where a player's does: `key` holds an SDL key (the keyboard
 * state the bindings read, plus the key events the menu and dev keys read),
 * `pad` holds buttons of an SDL virtual game controller, `action` holds an
 * action itself. Screenshots come from the picture or from the renderer after
 * everything the window draws (the toast, the menu, the dev bar). */

#if NESRECOMP_DEBUG_TCP
static int      s_pad_hold[SDL_CONTROLLER_BUTTON_MAX];
static int      s_act_hold[CYC_INPUT_PLAYERS][CYC_INPUT_BUTTONS];
static int      s_game_hold[CYC_INPUT_PLAYERS][CYC_GAME_BUTTONS];
static int      s_sc_hold[CYC_SC_COUNT];
static char     s_ui_shot[1024];
static int      s_ui_shot_id = -1;
#endif
static char     s_toast_title[64], s_toast_body[256];
static bool     s_toast_up;
static bool menu_open(void);

#if NESRECOMP_DEBUG_TCP
static void push_key(SDL_Scancode sc, bool down)
{
    SDL_Event e;
    SDL_zero(e);
    e.type = down ? SDL_KEYDOWN : SDL_KEYUP;
    e.key.state = down ? SDL_PRESSED : SDL_RELEASED;
    e.key.keysym.scancode = sc;
    e.key.keysym.sym = SDL_GetKeyFromScancode(sc);
    e.key.windowID = s_win ? SDL_GetWindowID(s_win) : 0;
    SDL_PushEvent(&e);
}

static long hold_frames(const char *line, long def)
{
    long f = def;
    cyc_tcp_long(line, "frames", &f);
    return f < 1 ? 1 : f > 36000 ? 36000 : f;
}

static void tcp_key(int id, const char *line)
{
    char name[64];
    int sc;
    if (!cyc_tcp_str(line, "name", name, sizeof(name)) || !cyc_key_parse(name, &sc) || !sc) {
        cyc_tcp_err(id, "key: name must be an SDL key name (\"D\", \"Return\", \"Escape\", \"F1\")");
        return;
    }
    if (!s_key_hold[sc]) push_key((SDL_Scancode)sc, true);
    s_key_hold[sc] = (int)hold_frames(line, 3);
    cyc_tcp_ok(id, NULL);
}

static bool vpad_attach(void);
static void open_pads(void);
static void tcp_pad(int id, const char *line)
{
    char names[128];
    if (!cyc_tcp_str(line, "buttons", names, sizeof(names))) {
        cyc_tcp_err(id, "pad: buttons is SDL controller button names joined by + (\"leftshoulder\", \"a+start\")");
        return;
    }
    int v;
    if (!cyc_pad_parse(names, &v) || !(CYC_PAD_IS_BUTTON(v) || CYC_PAD_IS_COMBO(v))) {
        cyc_tcp_err(id, "pad: unknown button names");
        return;
    }
    if (!s_vpad_joy) {
        if (!vpad_attach()) { cyc_tcp_err(id, "pad: no virtual controller"); return; }
        SDL_PumpEvents();
        open_pads();
    }
    uint32_t mask = CYC_PAD_IS_BUTTON(v) ? 1u << (v - 1) : (uint32_t)(v - 1000);
    long frames = hold_frames(line, 3);
    for (int b = 0; b < SDL_CONTROLLER_BUTTON_MAX; ++b)
        if (mask & (1u << b)) {
            s_pad_hold[b] = (int)frames;
            SDL_JoystickSetVirtualButton(s_vpad_joy, b, 1);
        }
    cyc_tcp_ok(id, NULL);
}

static void tcp_action(int id, const char *line)
{
    char name[32];
    long player = 1;
    cyc_tcp_long(line, "player", &player);
    if (!cyc_tcp_str(line, "name", name, sizeof(name))) { cyc_tcp_err(id, "action: name"); return; }
    int frames = (int)hold_frames(line, 3);
    for (int s = 0; s < CYC_SC_COUNT; ++s)
        if (!strcmp(name, cyc_shortcut_key(s))) { s_sc_hold[s] = frames; cyc_tcp_ok(id, NULL); return; }
    for (int b = 0; b < CYC_INPUT_BUTTONS; ++b)
        if (!strcmp(name, cyc_button_key(b)) && player >= 1 && player <= CYC_INPUT_PLAYERS) {
            s_act_hold[player - 1][b] = frames;
            cyc_tcp_ok(id, NULL);
            return;
        }
    for (int b = 0; b < CYC_GAME_BUTTONS; ++b)
        if (!strcmp(name, cyc_game_button_key(b)) && player >= 1 && player <= CYC_INPUT_PLAYERS) {
            s_game_hold[player - 1][b] = frames; cyc_tcp_ok(id, NULL); return;
        }
    cyc_tcp_err(id, "action: a shortcut, NES button (a ... right), or game button (l, r)");
}

static void tcp_audio(int id, const char *line)
{
    (void)line;
    rab_stats a;
    bool fed;
    uint64_t stalls;
    const double fill = audio_observe(&a, &fed, &stalls);
    char f[640];
    snprintf(f, sizeof f,
        "\"device\":%s,\"rate\":%d,\"device_rate\":%d,\"queued_ms\":%.2f,\"fed\":%s,"
        "\"pushed\":%llu,\"pulled\":%llu,\"underruns\":%llu,\"overflow_drops\":%llu,"
        "\"concealed_events\":%llu,\"concealed_frames\":%llu,\"stall_silences\":%llu,\"correction\":%.6f",
        s_audio_dev ? "true" : "false", s_audio_rate, s_audio_device_rate, fill, fed ? "true" : "false",
        (unsigned long long)a.pushed_frames, (unsigned long long)a.pulled_frames,
        (unsigned long long)a.underrun_events, (unsigned long long)a.overflow_drops,
        (unsigned long long)a.stretch_events, (unsigned long long)a.stretch_frames,
        (unsigned long long)stalls, a.last_correction);
    cyc_tcp_ok(id, f);
}

static void tcp_headroom(int id, const char *line)
{
    (void)line;
#if NESRECOMP_HEADROOM_COUNTERS
    char *report = (char *)malloc(16384), *fields = (char *)malloc(32768);
    if (!report || !fields) {
        free(report); free(fields);
        cyc_tcp_err(id, "measurement report allocation failed");
        return;
    }
    hr_report(report, 16384);
    memcpy(fields, "\"report\":", 9);
    cyc_tcp_quote(report, fields + 9, 32768 - 9);
    cyc_tcp_ok(id, fields);
    free(report); free(fields);
#else
    cyc_tcp_err(id, "measurement counters disabled in this build");
#endif
}

static void tcp_state(int id, const char *line)
{
    (void)line;
    char f[4096], t[160], b[400], h[96], save[96];
    cyc_tcp_quote(s_toast_up ? s_toast_title : "", t, sizeof(t));
    cyc_tcp_quote(s_toast_up ? s_toast_body : "", b, sizeof(b));
    cyc_tcp_quote(s_fds ? cyc_host_hle_text() : "", h, sizeof(h));
    cyc_tcp_quote(s_fds ? cyc_host_disk_save_status() : "", save, sizeof(save));
    char hint[64], hq[96];
    cyc_binding_hint(&s_set.bind.shortcut[CYC_SC_DISK], hint, sizeof(hint));
    cyc_tcp_quote(hint, hq, sizeof(hq));
    int w, hh;
    picture(&w, &hh);
    snprintf(f, sizeof(f),
             "\"frame\":%ld,\"menu_open\":%s,\"fds\":%s,\"side\":%d,\"sides\":%u,\"motor\":%s,\"writing\":%s,"
             "\"toast\":{\"visible\":%s,\"title\":%s,\"body\":%s},\"hle\":%s,\"disk_save\":%s,\"disk_binding\":%s,"
             "\"picture\":[%d,%d],\"dev_ui\":%s,\"recomp_ui\":%s,\"native\":%s,"
               "\"vsync_requested\":%s,\"vsync_active\":%s,\"audio_synthesis\":\"%s\","
               "\"native_cycles\":%llu,\"interpreted_rom_cycles\":%llu,\"interpreted_ram_cycles\":%llu,"
               "\"interpreted_prg_ram_cycles\":%llu,\"interpreted_other_cycles\":%llu",
             s_frames_done, menu_open() ? "true" : "false", s_fds ? "true" : "false", s_fds ? cyc_fds_side() : -1,
             s_fds ? cyc_fds_side_count() : 0, s_fds && cyc_fds_motor_on() ? "true" : "false",
             s_fds && cyc_fds_writing() ? "true" : "false", s_toast_up ? "true" : "false", t, b, h, save, hq, w, hh,
#ifdef CYC_DEV_UI
             "true",
#else
             "false",
#endif
#ifdef CYC_WITH_RECOMP_UI
             "true",
#else
             "false",
#endif
             cyc_run_native ? "true" : "false", s_set.vsync ? "true" : "false",
               renderer_synced() ? "true" : "false",
               cyc_audio_synthesis() == CYC_AUDIO_SYNTH_BAND_LIMITED ? "band-limited" : "legacy",
               (unsigned long long)cyc_run_native_cycles, (unsigned long long)cyc_run_interp_rom_cycles,
               (unsigned long long)cyc_run_interp_ram_cycles, (unsigned long long)cyc_run_interp_prg_ram_cycles,
               (unsigned long long)cyc_run_interp_other_cycles);
    /* the controllers the window reads, and the buttons it sees held */
    size_t at = strlen(f);
    at += (size_t)snprintf(f + at, sizeof(f) - at, ",\"pads\":[");
    for (int i = 0; i < s_pad_count && at < sizeof(f) - 64; ++i) {
        uint32_t held = 0;
        for (int bt = 0; bt < SDL_CONTROLLER_BUTTON_MAX; ++bt)
            if (SDL_GameControllerGetButton(s_pads[i], (SDL_GameControllerButton)bt)) held |= 1u << bt;
        at += (size_t)snprintf(f + at, sizeof(f) - at, "%s{\"guid\":\"%s\",\"buttons\":%u}", i ? "," : "", s_pad_guid[i], held);
    }
    snprintf(f + at, sizeof(f) - at, "]");
#ifdef CYC_WITH_RECOMP_UI
    char history[320]; cyc_state_ui_status(history, sizeof(history));
    size_t used = strlen(f);
    snprintf(f + used, sizeof(f) - used, ",%s", history);
#endif
    cyc_tcp_ok(id, f);
}

/* One bug-report file from the replay recorder (cyc_replay_report): the
 * newest segments, the machine now, the picture and an optional "text". */
static void tcp_replay_report(int id, const char *line)
{
    char text[1024] = "", path[1400], q[1500], f[1600];
    cyc_tcp_str(line, "text", text, sizeof(text));
    int w, h;
    const uint32_t *pic = picture(&w, &h);
    if (!cyc_replay_report(pic, (unsigned)w, (unsigned)h, text, path, sizeof(path))) {
        cyc_tcp_err(id, "replay_report: replay recording is not running");
        return;
    }
    cyc_tcp_quote(path, q, sizeof(q));
    snprintf(f, sizeof(f), "\"path\":%s", q);
    cyc_tcp_ok(id, f);
}

static void tcp_screenshot(int id, const char *line)
{
    char layer[16] = "picture", path[1024];
    cyc_tcp_str(line, "layer", layer, sizeof(layer));
    if (!cyc_tcp_str(line, "path", path, sizeof(path))) { cyc_tcp_err(id, "screenshot: path"); return; }
    if (!strcmp(layer, "picture")) {
        int w, h;
        const uint32_t *pic = picture(&w, &h);
        if (rp_png_write_argb(path, pic, w, h, w) != 0) { cyc_tcp_err(id, "cannot write the file"); return; }
        char q[1100], fl[1200];
        cyc_tcp_quote(path, q, sizeof(q));
        snprintf(fl, sizeof(fl), "\"path\":%s,\"size\":[%d,%d]", q, w, h);
        cyc_tcp_ok(id, fl);
    } else if (!strcmp(layer, "ui")) {
        snprintf(s_ui_shot, sizeof(s_ui_shot), "%s", path);   /* read back after the next draw */
        s_ui_shot_id = id;
    } else {
        cyc_tcp_err(id, "screenshot: layer is picture (the game alone) or ui (what the window presents)");
    }
}

static void tcp_menu(int id, const char *line)
{
#ifdef CYC_WITH_RECOMP_UI
    bool want;
    if (!s_have_menu) { cyc_tcp_err(id, "menu: this window has no runtime menu"); return; }
    if (cyc_tcp_bool(line, "open", &want) && want != menu_open()) cyc_ui_toggle_menu();
    char in[16];
    if (cyc_tcp_str(line, "nav", in, sizeof(in))) {
        static const char *const NAMES[] = { "toggle", "back", "up", "down", "left", "right", "accept" };
        int k = -1;
        for (int i = 0; i < 7; ++i) if (!strcmp(in, NAMES[i])) k = i;
        if (k < 0) { cyc_tcp_err(id, "menu: nav is toggle, back, up, down, left, right or accept"); return; }
        cyc_ui_nav(k, false);
    }
    cyc_tcp_ok(id, menu_open() ? "\"open\":true" : "\"open\":false");
#else
    (void)line;
    cyc_tcp_err(id, "menu: built without recomp-ui");
#endif
}

static void tcp_disk(int id, const char *line)
{
    char what[16] = "press";
    long side = -1;
    cyc_tcp_str(line, "do", what, sizeof(what));
    cyc_tcp_long(line, "side", &side);
    if (!s_fds) { cyc_tcp_err(id, "disk: not a disk program"); return; }
    uint64_t now = SDL_GetTicks64();
    bool ok = true;
    if (!strcmp(what, "press")) ok = cyc_host_disk_press(now, s_frames_done) != CYC_DISK_PRESS_NONE;
    else if (!strcmp(what, "choose")) ok = side >= 0 && cyc_host_disk_choose(now, s_frames_done, (unsigned)side) != CYC_DISK_PRESS_NONE;
    else if (!strcmp(what, "eject")) ok = cyc_host_disk_eject(s_frames_done);
    else if (!strcmp(what, "insert")) ok = side >= 0 && cyc_host_disk_insert(s_frames_done, (unsigned)side);
    else { cyc_tcp_err(id, "disk: do is press, choose, eject or insert"); return; }
    if (ok) cyc_tcp_ok(id, NULL);
    else cyc_tcp_err(id, "disk: refused (see the drive state)");
}

static void tcp_hle(int id, const char *line)
{
    char word[32], value[16];
    if (!cyc_tcp_str(line, "axis", word, sizeof(word)) || !cyc_tcp_str(line, "value", value, sizeof(value))) {
        cyc_tcp_err(id, "hle: axis (auto-swap, fast-load, ...) and value (on, off, default)");
        return;
    }
    unsigned n;
    const NesFdsHleAxis *ax = nes_fds_hle_axes(&n);
    for (unsigned a = 0; a < n; ++a) {
        if (strcmp(word, ax[a].word)) continue;
        int8_t v = !strcmp(value, "on") ? 1 : !strcmp(value, "off") ? 0 : -1;
        *nes_fds_hle_ask_axis(&s_set.fds_hle, &ax[a]) = v;       /* what the menu row does */
        cyc_host_hle_user_set(a, v);
        save_settings();
        char q[96], fl[160];
        cyc_tcp_quote(cyc_host_hle_text(), q, sizeof(q));
        snprintf(fl, sizeof(fl), "\"hle\":%s", q);
        cyc_tcp_ok(id, fl);
        return;
    }
    cyc_tcp_err(id, "hle: unknown axis");
}

static void tcp_read_ram(int id, const char *line)
{
    long addr = 0, len = 1;
    cyc_tcp_long(line, "addr", &addr);
    cyc_tcp_long(line, "len", &len);
    if (len < 1 || len > 4096 || addr < 0 || addr + len > 0x10000) { cyc_tcp_err(id, "read_ram: addr, len (<= 4096)"); return; }
    char *hex = (char *)malloc((size_t)len * 2 + 32);
    if (!hex) return;
    size_t at = (size_t)sprintf(hex, "\"hex\":\"");
    for (long i = 0; i < len; ++i) {
        uint8_t v = 0;
        cyc_debug_peek((uint16_t)(addr + i), &v);
        at += (size_t)sprintf(hex + at, "%02X", v);
    }
    sprintf(hex + at, "\"");
    cyc_tcp_ok(id, hex);
    free(hex);
}

/* QA cheats (cyc_cheat.h): {"cmd":"cheat","text":"HOLD 06C0 1C"} applies one
 * command now; {"cmd":"write_ram","addr":N,"val":N} is a one-byte poke. */
static bool cheats_refused_online(int id)
{
#ifdef NESRECOMP_NET
    if (nes_netplay_active()) { cyc_tcp_err(id, "cheats are unavailable during online play"); return true; }
#else
    (void)id;
#endif
    return false;
}

static void tcp_cheat_reply(int id)
{
    char list[1024], q[1100], fl[1200];
    cyc_cheat_describe(list, sizeof list);
    cyc_tcp_quote(list, q, sizeof q);
    snprintf(fl, sizeof fl, "\"holds\":%u,\"active\":%s", cyc_cheat_hold_count(), q);
    cyc_tcp_ok(id, fl);
}

static void tcp_cheat(int id, const char *line)
{
    if (cheats_refused_online(id)) return;
    char text[128] = "";
    if (cyc_tcp_str(line, "text", text, sizeof text)) {
        CycCheat cheat;
        char err[96];
        if (!cyc_cheat_parse(text, &cheat, err, sizeof err)) { cyc_tcp_err(id, err); return; }
        cyc_cheat_apply_now(&cheat);
    }
    tcp_cheat_reply(id);
}

static void tcp_write_ram(int id, const char *line)
{
    if (cheats_refused_online(id)) return;
    long addr = -1, val = -1;
    cyc_tcp_long(line, "addr", &addr);
    cyc_tcp_long(line, "val", &val);
    bool ram = (addr >= 0 && addr < 0x2000) || (addr >= 0x6000 && addr < 0xE000);
    if (!ram || val < 0 || val > 255) { cyc_tcp_err(id, "write_ram: addr ($0000-$1FFF, $6000-$DFFF), val 0..255"); return; }
    CycCheat poke = { CYC_CHEAT_POKE, (uint16_t)addr, (uint16_t)addr, (uint8_t)val };
    cyc_cheat_apply_now(&poke);
    tcp_cheat_reply(id);
}

#if NESRECOMP_DEBUG_RINGS
static void tcp_ring(int id, const char *line)
{
    char path[1024];
    long first = 0, last = -1;
    if (!cyc_tcp_str(line, "path", path, sizeof(path))) { cyc_tcp_err(id, "ring_dump: path [first, last]"); return; }
    cyc_tcp_long(line, "first", &first);
    cyc_tcp_long(line, "last", &last);
    FILE *f = fopen(path, "w");
    if (!f) { cyc_tcp_err(id, "cannot write the file"); return; }
    cyc_ring_dump(f, (uint32_t)first, last < 0 ? UINT32_MAX : (uint32_t)last);
    fclose(f);
    cyc_tcp_ok(id, NULL);
}
#endif

static void tcp_state_file(int id, const char *line, bool save)
{
    char path[1024], err[256];
    if (!cyc_tcp_str(line, "path", path, sizeof(path))) { cyc_tcp_err(id, save ? "save_state: path" : "load_state: path"); return; }
    if (save ? save_state_to(path, err, sizeof(err)) : load_state_from(path, err, sizeof(err))) {
        char f[64];
        snprintf(f, sizeof(f), "\"frame\":%ld", s_frames_done);
        cyc_tcp_ok(id, f);
    } else {
        cyc_tcp_err(id, err);
    }
}
static void tcp_save_state(int id, const char *line) { tcp_state_file(id, line, true); }
static void tcp_load_state(int id, const char *line) { tcp_state_file(id, line, false); }

static void tcp_video(int id, const char *line)
{
#ifdef NESRECOMP_NET
    if(nes_netplay_active()){cyc_tcp_err(id,"The room sets the online width");return;}
#endif
    char mode[16];
    if (cyc_tcp_str(line, "mode", mode, sizeof(mode))) {
        int m;
        if (!nes_video_geometry_parse(mode, &m)) { cyc_tcp_err(id, "video: mode is stock, 16:9, 21:9, 32:9 or fit"); return; }
        cyc_video_set_mode(m);
    }
    int ow = 0, oh = 0;
    SDL_GetRendererOutputSize(s_ren, &ow, &oh);
    char f[200];
    snprintf(f, sizeof(f), "\"mode\":\"%s\",\"width\":%d,\"native_x0\":%d,\"drawable\":[%d,%d],\"compositor\":%s",
             nes_video_geometry_name(cyc_video_mode()), cyc_video_width(), cyc_video_native_x0(), ow, oh,
             cyc_render_has_compositor() ? "true" : "false");
    cyc_tcp_ok(id, f);
}

static void tcp_window_size(int id, const char *line)
{
    long w = 0, h = 0;
    if (!cyc_tcp_long(line, "w", &w) || !cyc_tcp_long(line, "h", &h) || w < 64 || h < 60 || w > 8192 || h > 8192) {
        cyc_tcp_err(id, "window_size: w, h");
        return;
    }
    SDL_SetWindowSize(s_win, (int)w, (int)h);
    cyc_tcp_ok(id, NULL);
}

static void tcp_mod_stats(int id, const char *line)
{
    (void)line;
    CycHookStats hs;
    CycModStats ms;
    CycRenderStats rs;
    cyc_hooks_stats(-1, &hs);
    cyc_mod_stats(&ms);
    cyc_render_stats(&rs);
    char f[512];
    snprintf(f, sizeof(f),
             "\"hook_sites\":%u,\"armed\":%s,\"fired\":%llu,\"handled\":%llu,\"mismatched\":%llu,\"scopes\":%llu,"
             "\"calls\":%llu,\"call_cycles\":%llu,\"call_failures\":%llu,\"composed\":%llu,\"pillarboxed\":%llu,"
             "\"native\":%llu",
             cyc_native_hook_site_count, cyc_hooks_armed ? "true" : "false", (unsigned long long)hs.fired,
             (unsigned long long)hs.handled, (unsigned long long)hs.mismatched, (unsigned long long)ms.scopes,
             (unsigned long long)ms.calls, (unsigned long long)ms.cycles, (unsigned long long)ms.failures,
             (unsigned long long)rs.composed, (unsigned long long)rs.pillarboxed, (unsigned long long)rs.native);
    cyc_tcp_ok(id, f);
}

/* Coverage while playing: where the CPU cycles went (recompiled code or the
 * interpreter, split as cyc_run.h does) and, with --play-miss-log, the ROM
 * instruction starts this run met on the interpreter for the first time, the
 * latest first. A tool polls it to show whether a session still finds code. */
static void tcp_coverage(int id, const char *line)
{
    (void)line;
    char f[1200];
    int at = snprintf(f, sizeof(f),
                      "\"frame\":%ld,\"native\":%s,\"native_cycles\":%llu,\"interp_rom_cycles\":%llu,"
                      "\"interp_ram_cycles\":%llu,\"interp_prg_ram_cycles\":%llu,\"interp_other_cycles\":%llu,"
                      "\"logging\":%s,\"new_rom\":%u,\"recent\":[",
                      s_frames_done, cyc_run_native ? "true" : "false",
                      (unsigned long long)cyc_run_native_cycles, (unsigned long long)cyc_run_interp_rom_cycles,
                      (unsigned long long)cyc_run_interp_ram_cycles, (unsigned long long)cyc_run_interp_prg_ram_cycles,
                      (unsigned long long)cyc_run_interp_other_cycles, cyc_run_miss ? "true" : "false",
                      cyc_run_miss_new);
    unsigned n = cyc_run_miss_new < CYC_RUN_MISS_RECENT ? cyc_run_miss_new : CYC_RUN_MISS_RECENT;
    for (unsigned k = 0; k < n && at < (int)sizeof(f) - 32; ++k) {
        unsigned index = cyc_run_miss_recent[(cyc_run_miss_new - 1 - k) % CYC_RUN_MISS_RECENT], bank;
        uint16_t addr;
        cyc_run_miss_decode(index, &bank, &addr);
        at += snprintf(f + at, sizeof(f) - (size_t)at, "%s\"%02X:%04X\"", k ? "," : "", bank, addr);
    }
    snprintf(f + at, sizeof(f) - (size_t)at, "]");
    cyc_tcp_ok(id, f);
}

#ifdef CYC_WITH_RECOMP_UI
/* Offline QA: one Mods feature on/off as the runtime menu's row does it: the
 * provider's feature_enable, a commit for the running image (which persists
 * it), then the plugins activate again (state_mods_changed). */
static void tcp_mod_feature(int id, const char *line)
{
#ifdef NESRECOMP_NET
    /* Reject before feature_enable/commit can change persisted preferences.
     * A title callback may refuse activation after that write is already done. */
    if (nes_netplay_active()) {
        cyc_tcp_err(id, "Mods cannot be changed during online play");
        return;
    }
#endif
    const RecompLauncherCModProvider *p = (const RecompLauncherCModProvider *)cyc_session_mods_provider();
    char package[RECOMP_LAUNCHER_MOD_ID_MAX], feature[RECOMP_LAUNCHER_MOD_ID_MAX];
    bool enabled = false;
    if (!p || !p->feature_enable || !p->commit) { cyc_tcp_err(id, "mod_feature: this program has no mod catalog"); return; }
    if (!cyc_tcp_str(line, "package", package, sizeof(package)) || !cyc_tcp_str(line, "feature", feature, sizeof(feature)) ||
        !cyc_tcp_bool(line, "enabled", &enabled)) {
        cyc_tcp_err(id, "mod_feature: package, feature, enabled (true|false)");
        return;
    }
    int ok = p->feature_enable(p->ctx, package, feature, enabled ? 1 : 0) && p->commit(p->ctx, s_image);
    if (!ok) {
        const char *why = p->last_error ? p->last_error(p->ctx) : NULL;
        cyc_tcp_err(id, why && *why ? why : "mod_feature: not applied");
        return;
    }
    state_mods_changed();
    cyc_tcp_ok(id, NULL);
}
#endif

static void tcp_quit(int id, const char *line)
{
    (void)line;
    cyc_tcp_ok(id, NULL);
    s_running = false;
}

static void tcp_ping(int id, const char *line)
{
    (void)line;
    char f[64];
    snprintf(f, sizeof(f), "\"frame\":%ld", s_frames_done);
    cyc_tcp_ok(id, f);
}

static bool review_control_allowed(int id) {
#ifdef NESRECOMP_NET
    if(nes_netplay_active()) {
        cyc_tcp_err(id,"pause/step controls require offline play");return false;
    }
#endif
    return true;
}
static void review_status(int id) {
    char fields[96];
    snprintf(fields,sizeof fields,"\"frame\":%ld,\"paused\":%s",
             s_frames_done,s_review_paused?"true":"false");
    cyc_tcp_ok(id,fields);
}
static void review_cancel_step(void) {
    if(s_review_step_id>=0) cyc_tcp_err(s_review_step_id,"step cancelled by runtime control");
    s_review_step_id=-1;s_review_steps=0;
}
static void tcp_pause(int id,const char *line) {
    (void)line;if(!review_control_allowed(id))return;
    review_cancel_step();s_review_paused=true;
    if(s_audio_dev){SDL_PauseAudioDevice(s_audio_dev,1);audio_silence();}
    review_status(id);
}
static void tcp_resume(int id,const char *line) {
    (void)line;if(!review_control_allowed(id))return;
    review_cancel_step();s_review_paused=false;
    if(s_audio_dev)SDL_PauseAudioDevice(s_audio_dev,0);
    review_status(id);
}
static void tcp_step(int id,const char *line) {
    if(!review_control_allowed(id))return;
    long frames=1;cyc_tcp_long(line,"frames",&frames);
    if(frames<1 || frames>100000 || !s_review_paused || s_review_step_id>=0) {
        cyc_tcp_err(id,"step: pause first; frames1..100000; one request at a time");return;
    }
    s_review_steps=frames;s_review_step_id=id;
    /* Reply after the final frame and audio producer complete. No wall-clock
     * deadline changes or terminates this finite requested workload. */
}

#endif /* NESRECOMP_DEBUG_TCP */

/* Where native column 0 sits in the last picture() of width w: the game
 * compositor's declared origin (cyc_render.h), centered otherwise. */
static int picture_native_origin(int w)
{
    if (w <= 256) return 0;
    return s_picture_rendered ? cyc_render_native_origin(w) : (w - 256) / 2;
}

/* A window point as the Zapper's aim in native columns (-1 off the console's
 * screen) and, through px/py when given, as picture coordinates (-1 outside). */
static void zapper_window_point(int wx, int wy, int *x, int *y, int *px, int *py)
{
    float lx, ly;
    SDL_RenderWindowToLogical(s_ren, wx, wy, &lx, &ly);
    int w, h;
    picture(&w, &h);
    bool inside = lx >= 0 && lx < (float)w && ly >= 0 && ly < (float)h;
    if (px) *px = inside ? (int)lx : -1;
    if (py) *py = inside ? (int)ly : -1;
    lx -= (float)picture_native_origin(w);
    if (lx < 0 || lx >= 256 || ly < 0 || ly >= 240) *x = *y = -1;
    else { *x = (int)lx; *y = (int)ly; }
}

/* The OS pointer is hidden exactly while the host draws its Zapper crosshair
 * (present_frame) and the window has input focus; any other time it shows,
 * since with Crosshair off the pointer is the only aim reference. A state
 * change, not a call per frame. */
static bool s_pointer_hidden;
static void pointer_hidden(bool hide)
{
    if (hide == s_pointer_hidden) return;
    s_pointer_hidden = hide;
    SDL_ShowCursor(hide ? SDL_DISABLE : SDL_ENABLE);
}

static void zapper_mouse_frame(void)
{
    CycZapperState gun;
    cyc_zapper_state(&gun);
    if (!gun.port || s_zapper_override) return;
    int wx, wy, x = -1, y = -1;
    Uint32 buttons = SDL_GetMouseState(&wx, &wy);
    bool trigger = (buttons & SDL_BUTTON(SDL_BUTTON_LEFT)) != 0;
    if (s_zapper_release) {
        if (!trigger) s_zapper_release = false;
        trigger = false;
    }
    bool aiming = s_set.zapper_mouse && (SDL_GetWindowFlags(s_win) & SDL_WINDOW_MOUSE_FOCUS);
    s_aim_x = s_aim_y = -1;
    if (aiming) zapper_window_point(wx, wy, &x, &y, &s_aim_x, &s_aim_y);
    cyc_set_zapper(x, y, aiming && trigger);
}

#if NESRECOMP_DEBUG_TCP
static void tcp_zapper(int id, const char *line)
{
    CycZapperState gun;
    cyc_zapper_state(&gun);
    if (!gun.port) { cyc_tcp_err(id, "no Zapper attached"); return; }
    bool mouse, trigger = gun.trigger;
    long x = gun.x, y = gun.y, wx, wy;
    bool set = cyc_tcp_long(line, "x", &x);
    set |= cyc_tcp_long(line, "y", &y);
    set |= cyc_tcp_bool(line, "trigger", &trigger);
    if (cyc_tcp_long(line, "window_x", &wx) && cyc_tcp_long(line, "window_y", &wy)) {
        int px, py;
        zapper_window_point((int)wx, (int)wy, &px, &py, NULL, NULL);
        x = px; y = py; set = true;
    }
    if (set) { s_zapper_override = true; cyc_set_zapper((int)x, (int)y, trigger); }
    if (cyc_tcp_bool(line, "mouse", &mouse)) s_zapper_override = !mouse;
    cyc_zapper_state(&gun);
    int pw, ph;
    picture(&pw, &ph);
    char fields[320];
    snprintf(fields, sizeof(fields), "\"port\":%u,\"aim\":[%d,%d],\"trigger\":%s,\"light\":%s,\"mouse\":%s,"
             "\"mouse_enabled\":%s,\"crosshair\":%s,\"picture_width\":%d,\"native_origin\":%d",
             gun.port, gun.x, gun.y, gun.trigger ? "true" : "false", gun.light ? "true" : "false",
             s_zapper_override ? "false" : "true", s_set.zapper_mouse ? "true" : "false",
             s_set.zapper_crosshair ? "true" : "false", pw, picture_native_origin(pw));
    cyc_tcp_ok(id, fields);
}

#if NESRECOMP_DEBUG_TCP
static void tcp_interpolation(int id,const char *line) {
    (void)line;char fields[512];cyc_interpolation_json(fields,sizeof fields);cyc_tcp_ok(id,fields);
}
#endif
static void tcp_setup(void)
{
    int port = s_tcp_port;
    const char *env = getenv("NESRECOMP_CYC_TCP");
    if (!port && env && *env) port = atoi(env);
    if (!port) {
        /* debug.ini beside the executable turns it on at the documented port (docs/TCP.md) */
        char ini[1100];
        snprintf(ini, sizeof(ini), "%s", cyc_settings_default_path());
        char *cut = strrchr(ini, '/');
        if (cut) snprintf(cut + 1, sizeof(ini) - (size_t)(cut + 1 - ini), "debug.ini");
        FILE *f = fopen(ini, "r");
        if (f) { fclose(f); port = 4370; }
    }
    if (port <= 0) return;
    cyc_tcp_register("ping", "liveness; the frame counter", tcp_ping);
    cyc_tcp_register("pause", "pause simulation/audio without opening a menu (offline)", tcp_pause);
    cyc_tcp_register("resume", "resume simulation/audio (offline)", tcp_resume);
    cyc_tcp_register("step", "advance a paused runtime by frames (offline)", tcp_step);
    cyc_tcp_register("zapper", "aim x/y, trigger, mouse true; optional window_x/window_y", tcp_zapper);
    cyc_tcp_register("state", "frame, menu, drive, toast, HLE, disk save, bindings, build", tcp_state);
    cyc_tcp_register("interpolation", "presentation-only interpolation status", tcp_interpolation);
    cyc_tcp_register("headroom", "cumulative device and guest cost counters", tcp_headroom);
    cyc_tcp_register("replay_report", "one bug-report ZIP: the newest replay segments, the machine now, the picture; text (optional)", tcp_replay_report);
    cyc_tcp_register("audio", "the audio bridge: queued_ms, rates, pushed/pulled frames, underruns, overflow drops, concealed stalls", tcp_audio);
    cyc_tcp_register("key", "hold an SDL key through the bindings: name, frames", tcp_key);
    cyc_tcp_register("pad", "hold virtual game controller buttons: buttons (a+start), frames", tcp_pad);
    cyc_tcp_register("action", "hold an action: name (a..right, disk, menu, ...), player, frames", tcp_action);
    cyc_tcp_register("disk", "the drive: do press|choose|eject|insert, side", tcp_disk);
    cyc_tcp_register("menu", "the runtime menu: open true|false, nav up|down|left|right|accept|back|toggle", tcp_menu);
    cyc_tcp_register("hle", "an HLE axis as the menu sets it: axis, value on|off|default", tcp_hle);
    cyc_tcp_register("screenshot", "layer picture (the game) | ui (what the window presents), path", tcp_screenshot);
    cyc_tcp_register("read_ram", "CPU address space bytes: addr, len", tcp_read_ram);
    cyc_tcp_register("write_ram", "QA poke one RAM byte: addr, val", tcp_write_ram);
    cyc_tcp_register("cheat", "QA cheat: text \"POKE|HOLD|HOLD_MAX|HOLD_MIN addr[-last] byte [IF addr op byte]\" or \"UNHOLD addr|ALL\"; no text lists holds", tcp_cheat);
#if NESRECOMP_DEBUG_RINGS
    /* Development builds only: a player build has no event ring (cyc_ring.h). */
    cyc_tcp_register("ring_dump", "the event ring to a file: path, first, last", tcp_ring);
#endif
    cyc_tcp_register("save_state", "write a save state (cyc_state.h): path", tcp_save_state);
    cyc_tcp_register("load_state", "load a save state: path", tcp_load_state);
    cyc_tcp_register("video", "the presented width: mode stock|16:9|21:9|32:9|fit (optional)", tcp_video);
    cyc_tcp_register("window_size", "resize the window (Fit follows its drawable): w, h", tcp_window_size);
    cyc_tcp_register("mod_stats", "hook sites, isolated calls, compositor counts", tcp_mod_stats);
    cyc_tcp_register("coverage", "native/interpreted cycles; new ROM code met this run (--play-miss-log)", tcp_coverage);
#ifdef CYC_WITH_RECOMP_UI
    cyc_tcp_register("mod_feature", "a Mods feature on/off as the menu does: package, feature, enabled", tcp_mod_feature);
#endif
    cyc_tcp_register("quit", "close the window (the disk save is written first)", tcp_quit);
    cyc_chat_register_tcp();
    if (s_extras && s_extras->tcp_setup) s_extras->tcp_setup(s_extras->ctx);
    if (cyc_tcp_start(port)) printf("[cyc tcp] listening on 127.0.0.1:%d\n", port);
    else fprintf(stderr, "[cyc tcp] cannot listen on port %d\n", port);
    fflush(stdout);
}

/* Once per host loop: the held TCP inputs count down and let go. */
static void tcp_tick(void)
{
    for (int sc = 0; sc < SDL_NUM_SCANCODES; ++sc)
        if (s_key_hold[sc] && --s_key_hold[sc] == 0) push_key((SDL_Scancode)sc, false);
    for (int b = 0; b < SDL_CONTROLLER_BUTTON_MAX; ++b)
        if (s_pad_hold[b] && --s_pad_hold[b] == 0 && s_vpad_joy) SDL_JoystickSetVirtualButton(s_vpad_joy, b, 0);
    for (int p = 0; p < CYC_INPUT_PLAYERS; ++p)
        for (int b = 0; b < CYC_INPUT_BUTTONS; ++b)
            if (s_act_hold[p][b]) --s_act_hold[p][b];
    for (int p = 0; p < CYC_INPUT_PLAYERS; ++p)
        for (int b = 0; b < CYC_GAME_BUTTONS; ++b)
            if (s_game_hold[p][b]) --s_game_hold[p][b];
    for (int s = 0; s < CYC_SC_COUNT; ++s)
        if (s_sc_hold[s]) --s_sc_hold[s];
}

#endif /* NESRECOMP_DEBUG_TCP */

#ifdef NESRECOMP_PANEL_REVIEW
#include "recomp_diagnostics/review_server.h"

/* The panel polls on the window thread between completed machine frames.
 * Use the same restore path as the in-game menu, including title callbacks. */
static const char *panel_scene;

static void panel_status(void *ctx, RecompReviewStatus *out)
{
    (void)ctx;
    out->frame = s_frames_done;
    out->paused = s_review_paused;
    out->scene = panel_scene;
    out->phase = !s_review_paused ? "running" :
        !strcmp(panel_scene, "restored") ? "ready" : "paused";
    out->scripted_input = false;
}

static bool panel_pause(void *ctx, char *err, size_t size)
{
    (void)ctx;
    if (!states_available()) {
        snprintf(err, size, "Review requires offline play");
        return false;
    }
#if NESRECOMP_DEBUG_TCP
    review_cancel_step();
#endif
    s_review_paused = true;
    if (s_audio_dev) {
        SDL_PauseAudioDevice(s_audio_dev, 1);
        audio_silence();
    }
    return true;
}

static bool panel_resume(void *ctx, char *err, size_t size)
{
    (void)ctx;
    if (!states_available() || !strcmp(panel_scene, "failed")) {
        snprintf(err, size, "Prepare a valid offline scene first");
        return false;
    }
#if NESRECOMP_DEBUG_TCP
    review_cancel_step();
    for (int i = 0; i < SDL_NUM_SCANCODES; ++i)
        if (s_key_hold[i]) push_key((SDL_Scancode)i, false);
    for (int b = 0; b < SDL_CONTROLLER_BUTTON_MAX; ++b)
        if (s_pad_hold[b] && s_vpad_joy) SDL_JoystickSetVirtualButton(s_vpad_joy, b, 0);
    memset(s_key_hold, 0, sizeof s_key_hold);
    memset(s_pad_hold, 0, sizeof s_pad_hold);
    memset(s_act_hold, 0, sizeof s_act_hold);
    memset(s_game_hold, 0, sizeof s_game_hold);
    memset(s_sc_hold, 0, sizeof s_sc_hold);
#endif
    s_review_paused = false;
    if (s_audio_dev) SDL_PauseAudioDevice(s_audio_dev, 0);
    return true;
}

static bool panel_prepare(void *ctx, const char *id, const char *mode,
                          const char *args, char *err, size_t size)
{
    (void)id; (void)mode;
    char path[4096];
    panel_scene = "failed";
    if (!panel_pause(ctx, err, size)) return false;
    if (recomp_review_json_string(args, "state", path, sizeof path) != 1 || !path[0]) {
        snprintf(err, size, "Expected a current-build state path");
        return false;
    }
    if (!load_state_from(path, err, size)) return false;
    panel_scene = "restored";
    return true;
}

static bool panel_capture(void *ctx, const char *path, const char *view,
                          char *err, size_t size)
{
    (void)ctx; (void)view;
    int w, h;
    const uint32_t *argb = picture(&w, &h);
    unsigned char *rgba = malloc((size_t)w * h * 4);
    if (!rgba || SDL_ConvertPixels(w, h, SDL_PIXELFORMAT_ARGB8888, argb, w * 4,
                                   SDL_PIXELFORMAT_RGBA32, rgba, w * 4) != 0) {
        free(rgba);
        snprintf(err, size, "Cannot convert the presented frame");
        return false;
    }
    bool ok = recomp_review_write_png_rgba(path, w, h, rgba, w * 4, err, size);
    free(rgba);
    return ok;
}

static void panel_quit(void *ctx) { (void)ctx; request_quit(); }

static RecompReviewServer *panel_start(void)
{
    static const RecompReviewConfig config = {
        .engine = "nesrecomp",
        .build_json = "{\"purpose\":\"developer\""
#ifdef CYC_BUILD_VERSION
                      ",\"version\":\"" CYC_BUILD_VERSION "\""
#endif
#ifdef CYC_BUILD_REVISION
                      ",\"revision\":\"" CYC_BUILD_REVISION "\""
#endif
                      "}",
        .prepare = "in_process", .restart = "reprepare",
        .status = panel_status, .prepare_case = panel_prepare,
        .pause = panel_pause, .resume = panel_resume,
        .capture_png = panel_capture, .request_quit = panel_quit
    };
    if (!states_available() || s_vpad_path || cyc_host_window_scripted()) return NULL;
    char error[512] = {0};
    RecompReviewServer *server = recomp_review_create_from_env(&config, error, sizeof error);
    if (server) {
        panel_scene = "none";
        panel_pause(NULL, error, sizeof error);
    }
    if (*error) cyc_diagnostics_error("Review: %s\n", error);
    return server;
}
#endif

/* ---- the dev build's drive bar (under the picture, never in it) ---- */

#ifdef CYC_DEV_UI
static void bar_text(int x, int y, const char *s)
{
    for (; *s; ++s, x += 4) {
        const uint8_t *g = cyc_overlay_glyph(*s);
        if (!g) continue;
        for (int r = 0; r < 5; ++r)
            for (int c = 0; c < 3; ++c)
                if (g[r] & (4 >> c)) {
                    SDL_Rect px = { x + c, y + r, 1, 1 };
                    SDL_RenderFillRect(s_ren, &px);
                }
    }
}

static void draw_drive_bar(bool loading)
{
    int y0 = s_tex_h;
    SDL_Rect bar = { 0, y0, s_tex_w, BAR_ROWS };
    SDL_SetRenderDrawColor(s_ren, 24, 24, 32, 255);
    SDL_RenderFillRect(s_ren, &bar);
    char text[64], name[24];
    int side = cyc_fds_side();
    bool motor = cyc_fds_motor_on();
    SDL_Rect lamp = { 3, y0 + 2, 5, 5 };           /* red while the motor runs, as on the real drive */
    if (motor) SDL_SetRenderDrawColor(s_ren, 255, 48, 32, 255);
    else SDL_SetRenderDrawColor(s_ren, 70, 20, 20, 255);
    SDL_RenderFillRect(s_ren, &lamp);
    SDL_SetRenderDrawColor(s_ren, 230, 230, 230, 255);
    if (side >= 0) {
        cyc_disk_side_name(name, sizeof(name), side);
        snprintf(text, sizeof(text), "%s%s", name, motor ? " MOTOR" : "");
    } else {
        cyc_disk_side_name(name, sizeof(name), (int)cyc_host_disk_selected());
        snprintf(text, sizeof(text), "EMPTY - F1 INSERTS %s", name);
    }
    bar_text(11, y0 + 2, text);
    CycFdsHleStatus hle;
    cyc_fds_hle_status(&hle);
    char htext[64];
    if (hle.swap_target >= 0) {
        cyc_disk_side_name(name, sizeof(name), hle.swap_target);
        snprintf(htext, sizeof(htext), "AUTO SWAP TO %s", name);
    } else {
        snprintf(htext, sizeof(htext), "%s%s", cyc_host_hle_text(), loading ? " LOADING" : "");
    }
    SDL_SetRenderDrawColor(s_ren, 255, 210, 90, 255);
    bar_text(11, y0 + 9, htext);
    const char *save = cyc_host_disk_save_status();
    if (save && *save) {
        SDL_SetRenderDrawColor(s_ren, 150, 200, 255, 255);
        bar_text(s_tex_w - 2 - (int)strlen(save) * 4, y0 + 2, save);
    }
}

/* F1-F12 as the dev build uses them; false for any other key. */
static bool dev_key(SDL_Scancode sc)
{
    char msg[96] = "";
    unsigned axes;
    nes_fds_hle_axes(&axes);
    if (sc == SDL_SCANCODE_F2) {
        cyc_run_native = !cyc_run_native;
        snprintf(msg, sizeof(msg), "%s (F2)", cyc_run_native ? "recompiled code" : "interpreter only");
    } else if (sc == SDL_SCANCODE_F1 && s_fds) {
        if (cyc_fds_side() >= 0) cyc_host_disk_eject(s_frames_done);
        else cyc_host_disk_insert(s_frames_done, cyc_host_disk_selected());
    } else if (sc == SDL_SCANCODE_F3 && s_fds) {
        if (cyc_fds_side() < 0 && cyc_fds_side_count()) {
            cyc_host_disk_select((cyc_host_disk_selected() + 1) % cyc_fds_side_count());
            snprintf(msg, sizeof(msg), "select side %u (F3)", cyc_host_disk_selected());
        }
    } else if (sc == SDL_SCANCODE_F4 && s_fds) {
        s_bar = !s_bar;
        apply_settings();
        snprintf(msg, sizeof(msg), "drive bar %s (F4)", s_bar ? "shown" : "hidden");
    } else if (s_fds && sc >= SDL_SCANCODE_F6 && sc < SDL_SCANCODE_F6 + (int)axes && sc <= SDL_SCANCODE_F10) {
        snprintf(msg, sizeof(msg), "%s (F%d)", cyc_host_hle_toggle((int)(sc - SDL_SCANCODE_F6)), 6 + (int)(sc - SDL_SCANCODE_F6));
    } else {
        return false;
    }
    if (msg[0]) printf("[cyc dev] f=%ld %s\n", s_frames_done, msg);
    fflush(stdout);
    return true;
}
#endif

/* ---- presentation ---- */

static void present_shot(long frame)
{
    int w = 0, h = 0;
    SDL_GetRendererOutputSize(s_ren, &w, &h);
    uint32_t *px = (uint32_t *)malloc((size_t)w * (size_t)h * 4);
    if (!px) return;
    if (SDL_RenderReadPixels(s_ren, NULL, SDL_PIXELFORMAT_ARGB8888, px, w * 4) == 0) {
        char path[1024];
        const char *base = s_present_out, *dot = strrchr(base, '.');
        int stem = (int)(dot ? (size_t)(dot - base) : strlen(base));
        snprintf(path, sizeof(path), "%.*s_%05ld%s", stem, base, frame, dot ? dot : ".png");
        if (rp_png_write_argb(path, px, w, h, w) != 0) fprintf(stderr, "cannot write %s\n", path);
    }
    free(px);
}

/* In-between pictures can overlap a machine frame. The host's own crosshair
 * must use a snapshot too, rather than inspecting the live input device. */
static bool s_emu_frame_active;
static CycZapperState s_present_zapper;

static void show(bool loading, const char *toast_title, const char *toast_body)
{
    int w, h;
    const uint32_t *pic = NULL;
    SDL_Texture *gpu_texture=NULL;
#ifdef NESRECOMP_CYCLE_HDPACK
    s_gpu_picture=false;
    bool allow_gpu=hdpack_active()!=0;
#ifndef CYC_WITH_RECOMP_UI
    allow_gpu=allow_gpu && !toast_title;
#endif
    if(allow_gpu){
        w=256*hdpack_scale();h=240*hdpack_scale();
        if(!ensure_texture(w,h))return;
        if(!s_hd_gpu_tried){s_hd_gpu=cyc_hd_gpu_create(s_ren,rp_sdl2_texture(s_pres));s_hd_gpu_tried=true;
            if(!s_hd_gpu)fprintf(stderr,"[HD GPU] unavailable; portable pack resolution %d\n",hdpack_scale());}
        if(s_hd_gpu){
            uint64_t begin=SDL_GetPerformanceCounter();
            const HdJobFrame *jobs=cyc_hdpack_jobs(cyc_frame_argb());
            uint64_t prep_ns=(uint64_t)((SDL_GetPerformanceCounter()-begin)*1000000000.0/SDL_GetPerformanceFrequency());
            gpu_texture=cyc_hd_gpu_render(s_hd_gpu,jobs,(unsigned)s_set.hd_resolution,prep_ns);
            if(gpu_texture){s_gpu_picture=true;s_picture_rendered=false;}
        }
    }
#endif
    if(!gpu_texture)pic=picture(&w,&h);
#ifdef CYC_WITH_RECOMP_UI
    /* The rewind/save-state preview is downscaled only when something will
     * keep it: a rewind capture refreshes it just before the snapshot (frame
     * loop, when cyc_state_ui_capture_due), opening the state browser
     * refreshes it, and while a menu or the browser is open (a save there
     * takes the live preview) every present refreshes it. Ordinary presents
     * between captures do no thumbnail work, CPU or GPU path. */
    if(menu_open()){
        if(gpu_texture){
            int preview_w,preview_h;
            const uint32_t *preview=state_picture(&preview_w,&preview_h);
            cyc_state_ui_picture(preview,preview_w,preview_h);
        }else cyc_state_ui_picture(pic,w,h);
    }
#endif
    if (!ensure_texture(w, h)) return;
#ifndef CYC_WITH_RECOMP_UI
    /* no runtime UI: the toast goes into a copy of the picture */
    static uint32_t *copy;
    static size_t copy_len;
    if (toast_title) {
        size_t need = (size_t)w * (size_t)h;
        if (need > copy_len) { free(copy); copy = (uint32_t *)malloc(need * 4); copy_len = copy ? need : 0; }
        if (copy) {
            memcpy(copy, pic, need * 4);
            cyc_overlay_toast(copy, w, h, toast_title, toast_body);
            pic = copy;
        }
    }
#else
    (void)toast_title;
    (void)toast_body;
#endif
    if(!gpu_texture)rp_sdl2_upload(s_pres, pic, w * 4);
    SDL_SetRenderDrawColor(s_ren, 0, 0, 0, 255);
    SDL_RenderClear(s_ren);
    SDL_Rect dst = { 0, 0, w, h };
#ifdef NESRECOMP_CYCLE_HDPACK
    if(gpu_texture){
        /* already drawn at a multiple of the NES size: Sharp finishes it linearly */
        SDL_SetTextureScaleMode(gpu_texture,s_set.linear_filter||s_set.sharp_filter?SDL_ScaleModeLinear:SDL_ScaleModeNearest);
        cyc_hd_gpu_present_begin(s_hd_gpu);
    }
#endif
    SDL_Texture *display_texture = gpu_texture ? gpu_texture : rp_sdl2_texture(s_pres);
    if (s_set.shader_path[0] && !s_shader_tried) {
        s_shader_tried = true;
        s_shader = cyc_shader_create(s_ren, s_set.shader_path);
        if (!s_shader) fprintf(stderr, "[Video shader] unavailable; using standard SDL output\n");
    }
    bool allow_shader = s_shader != NULL;
#ifndef CYC_WITH_RECOMP_UI
    /* This fallback composites the drive toast into the picture texture. */
    allow_shader = allow_shader && !toast_title;
#endif
    bool shader_drawn = allow_shader &&
        cyc_shader_draw(s_shader, s_win, s_ren, display_texture, &dst, s_set.linear_filter != 0);
    if (!shader_drawn)
        rp_sdl2_copy(s_pres, display_texture, NULL, &dst, w, h, gpu_texture ? 0 : sharp_factor());
    CycZapperState gun;
    if (s_emu_frame_active) gun = s_present_zapper;
    else cyc_zapper_state(&gun);
    int aim_x = -1, aim_y = -1;
    if (gun.port && !s_zapper_override) aim_x = s_aim_x, aim_y = s_aim_y;
    else if (gun.port && gun.x >= 0) aim_x = gun.x + picture_native_origin(w), aim_y = gun.y;
    const bool crosshair = gun.port && s_set.zapper_crosshair && aim_x >= 0 && aim_x < w && !menu_open();
    pointer_hidden(crosshair && (SDL_GetWindowFlags(s_win) & SDL_WINDOW_INPUT_FOCUS));
    if (crosshair) {
        int x = aim_x, y = aim_y;
        SDL_SetRenderDrawColor(s_ren, 0, 0, 0, 255);
        SDL_Rect back = {x - 5, y - 1, 11, 3}; SDL_RenderFillRect(s_ren, &back);
        back.x = x - 1; back.y = y - 5; back.w = 3; back.h = 11; SDL_RenderFillRect(s_ren, &back);
        SDL_SetRenderDrawColor(s_ren, 255, 255, 255, 255);
        SDL_RenderDrawLine(s_ren, x - 4, y, x + 4, y);
        SDL_RenderDrawLine(s_ren, x, y - 4, x, y + 4);
    }
#ifdef CYC_DEV_UI
    if (s_bar) draw_drive_bar(loading);
#else
    (void)loading;
#endif
    cyc_chat_draw(s_ren);                                       /* live chat (cyc_chat.h), under the menu */
#ifdef CYC_WITH_RECOMP_UI
    cyc_ui_render();
#endif
#if NESRECOMP_DEBUG_TCP
    if (s_ui_shot_id >= 0) {
        /* the TCP server's `screenshot layer ui`: everything drawn this frame */
        int ow = 0, oh = 0;
        SDL_GetRendererOutputSize(s_ren, &ow, &oh);
        uint32_t *px = (uint32_t *)malloc((size_t)ow * (size_t)oh * 4);
        /* ReadPixels(NULL) reads only the current picture viewport. Capture
         * the whole window, including pillarboxes and the full-size menu. */
        SDL_Rect viewport;
        SDL_RenderGetViewport(s_ren, &viewport);
        SDL_RenderSetViewport(s_ren, NULL);
        bool ok = px && SDL_RenderReadPixels(s_ren, NULL, SDL_PIXELFORMAT_ARGB8888, px, ow * 4) == 0 &&
                  rp_png_write_argb(s_ui_shot, px, ow, oh, ow) == 0;
        SDL_RenderSetViewport(s_ren, &viewport);
        free(px);
        char q[1100], fl[1200];
        cyc_tcp_quote(s_ui_shot, q, sizeof(q));
        snprintf(fl, sizeof(fl), "\"path\":%s,\"size\":[%d,%d]", q, ow, oh);
        if (ok) cyc_tcp_ok(s_ui_shot_id, fl);
        else cyc_tcp_err(s_ui_shot_id, SDL_GetError());
        s_ui_shot_id = -1;
    }
#endif
}

/* ---- in-between pictures (cyc_host_extras.h present_rate) ----
 * Picture i after a machine frame's own picture (shown at s_ib.origin)
 * appears at origin + i * step and shows phase i * step / frame_ticks. Those
 * that begin before the next machine frame are presented after this one;
 * with a game whose present reads only its own snapshot
 * (present_from_snapshot), the rest are presented while the next machine
 * frame runs on the emulation thread, so a frame that takes most of its
 * 16.6 ms to emulate still gets evenly spaced pictures. */
static struct {
    bool   on;
    Uint64 origin, step, frame_ticks, i, draw;
} s_ib;
static FILE *cyc_pacing_log_file;
static Uint64 s_pace_frame_start, s_pace_emu_done, s_pace_extras_done;   /* CYC_PACING_LOG */

static void ib_present(Uint64 deadline, const char *toast_title, const char *toast_body)
{
    const Uint64 freq = SDL_GetPerformanceFrequency();
    FILE *pl = cyc_pacing_log_file;
    while (s_ib.on && s_ib.step && s_ib.i * s_ib.step + s_ib.step / 2 < s_ib.frame_ticks) {
        Uint64 target = s_ib.origin + s_ib.i * s_ib.step;
        Uint64 at = target - (s_ib.draw < target ? s_ib.draw : 0);
        Uint64 t = SDL_GetPerformanceCounter();
        if (at >= deadline || t >= deadline) {
            if (pl) fprintf(pl, " [%llu later]", (unsigned long long)s_ib.i);
            return;                               /* during the next frame, if at all */
        }
        if (t < at) {
            Uint32 wait_ms = (Uint32)((at - t) * 1000 / freq);
            if (wait_ms > 1) SDL_Delay(wait_ms - 1);
            while ((t = SDL_GetPerformanceCounter()) < at) {}
        }
        double phase = (double)(s_ib.i * s_ib.step) / (double)s_ib.frame_ticks;
        s_extras->present_phase(s_extras->ctx, phase);
        show(false, toast_title, toast_body);
#ifdef NESRECOMP_CYCLE_HDPACK
        if(s_gpu_picture)cyc_hd_gpu_present_end(s_hd_gpu);
#endif
        SDL_RenderPresent(s_ren);
        Uint64 done = SDL_GetPerformanceCounter(), d = done - t;
        if (pl) fprintf(pl, " [%llu at %+.2f shown %+.2f]", (unsigned long long)s_ib.i,
                        (double)((long long)(t - s_ib.origin)) * 1000.0 / (double)freq,
                        (double)((long long)(done - s_ib.origin)) * 1000.0 / (double)freq);
        if (d > s_ib.step / 2) d = s_ib.step / 2;        /* a VSync wait is not drawing time */
        s_ib.draw = s_ib.draw ? (s_ib.draw * 7 + d) / 8 : d;
        s_ib.i++;
    }
    s_ib.on = false;
}

/* The emulation thread: runs one machine frame (cyc_run_frame) when told,
 * while the main thread presents in-between pictures. Everything else the
 * window does with the machine stays on the main thread, between frames. */
static SDL_Thread *s_emu_thread;
static SDL_sem *s_emu_go, *s_emu_done;
static volatile int s_emu_quit;

static int emu_main(void *unused)
{
    (void)unused;
    cyc_affinity_pin(CYC_PIN_EMU);              /* a core of its own (cyc_affinity.h) */
    for (;;) {
        SDL_SemWait(s_emu_go);
        if (s_emu_quit) return 0;
        cyc_run_frame();
        SDL_SemPost(s_emu_done);
    }
}

static bool emu_start(void)
{
    if (!s_emu_thread) {
        if (!s_emu_go) s_emu_go = SDL_CreateSemaphore(0);
        if (!s_emu_done) s_emu_done = SDL_CreateSemaphore(0);
        if (!s_emu_go || !s_emu_done) return false;
        cyc_affinity_pin(CYC_PIN_MAIN);         /* before the thread: the plan is made here */
        s_emu_thread = SDL_CreateThread(emu_main, "nes-emulation", NULL);
        if (!s_emu_thread) return false;
    }
    SDL_SemPost(s_emu_go);
    return true;
}

static void emu_stop(void)
{
    if (!s_emu_thread) return;
    s_emu_quit = 1;
    SDL_SemPost(s_emu_go);
    SDL_WaitThread(s_emu_thread, NULL);
    s_emu_thread = NULL;
}

/* ---- input trace (diagnostics log) ----
 * Records the inputs that can open the menu, the state panels or load a state
 * (function and control keys, every controller button, triggers and sticks
 * past half travel, mouse clicks, focus changes) so a report of the game
 * "doing things by itself" shows what it received. Capped per session. */
static int s_trace_left = 4000;
static bool trace_states_open(void)
{
#ifdef CYC_WITH_RECOMP_UI
    return cyc_state_ui_is_open();
#else
    return false;
#endif
}
static void trace_input(const SDL_Event *ev, bool open)
{
    if (s_trace_left <= 0) return;
    char what[160] = "";
    switch (ev->type) {
    case SDL_KEYDOWN: {
        SDL_Scancode sc = ev->key.keysym.scancode;
        if (ev->key.repeat) return;
        bool control = (sc >= SDL_SCANCODE_F1 && sc <= SDL_SCANCODE_F12) || sc == SDL_SCANCODE_ESCAPE ||
                       sc == SDL_SCANCODE_TAB || sc == SDL_SCANCODE_BACKSPACE;
        bool menu_key = open || trace_states_open();
        if (!control && !menu_key) return;   /* gameplay keys stay out of the log */
        snprintf(what, sizeof(what), "key %s%s", SDL_GetScancodeName(sc), menu_key ? " (menu open)" : "");
        break;
    }
    case SDL_CONTROLLERBUTTONDOWN:
        snprintf(what, sizeof(what), "pad %d button %s%s", (int)ev->cbutton.which,
                 SDL_GameControllerGetStringForButton((SDL_GameControllerButton)ev->cbutton.button),
                 open || trace_states_open() ? " (menu open)" : "");
        break;
    case SDL_CONTROLLERAXISMOTION: {
        static int8_t past[8][SDL_CONTROLLER_AXIS_MAX];
        int pad = (int)(ev->caxis.which & 7), ax = ev->caxis.axis;
        if (ax < 0 || ax >= SDL_CONTROLLER_AXIS_MAX) return;
        int v = ev->caxis.value;
        int8_t now = v > 16384 ? 1 : v < -16384 ? -1 : 0;
        if (now == past[pad][ax]) return;
        past[pad][ax] = now;
        if (!now) return;
        snprintf(what, sizeof(what), "pad %d axis %s %d", (int)ev->caxis.which,
                 SDL_GameControllerGetStringForAxis((SDL_GameControllerAxis)ax), v);
        break;
    }
    case SDL_MOUSEBUTTONDOWN:
        snprintf(what, sizeof(what), "mouse button %d at %d,%d%s%s", ev->button.button, ev->button.x, ev->button.y,
                 ev->button.which == SDL_TOUCH_MOUSEID ? " (touch)" : "", open || trace_states_open() ? " (menu open)" : "");
        break;
    case SDL_CONTROLLERDEVICEADDED: snprintf(what, sizeof(what), "controller added %d", (int)ev->cdevice.which); break;
    case SDL_CONTROLLERDEVICEREMOVED: snprintf(what, sizeof(what), "controller removed %d", (int)ev->cdevice.which); break;
    case SDL_WINDOWEVENT:
        if (ev->window.event == SDL_WINDOWEVENT_FOCUS_GAINED) snprintf(what, sizeof(what), "window focus gained");
        else if (ev->window.event == SDL_WINDOWEVENT_FOCUS_LOST) snprintf(what, sizeof(what), "window focus lost");
        else return;
        break;
    default: return;
    }
    --s_trace_left;
    cyc_diagnostics_note("[input] f=%ld %s%s", s_frames_done, what, s_trace_left ? "" : " (trace limit reached)");
}

/* The source of a shortcut that just fired: its key, its controller binding, or TCP. */
static void trace_shortcut(int sc, const CycInputFrame *in)
{
    const CycBinding *b = &s_set.bind.shortcut[sc];
    const char *src = "?";
#if NESRECOMP_DEBUG_TCP
    if (s_sc_hold[sc]) src = "tcp";
    else
#endif
    if (b->key > 0 && b->key < in->key_count && in->keys[b->key]) src = SDL_GetScancodeName((SDL_Scancode)b->key);
    else if (b->pad) src = "controller";
    uint32_t buttons = 0;
    for (int i = 0; i < in->pad_count; ++i) buttons |= in->pad_buttons[i];
    int lt = in->pad_count ? in->pad_axes[0][SDL_CONTROLLER_AXIS_TRIGGERLEFT] : 0;
    int rt = in->pad_count ? in->pad_axes[0][SDL_CONTROLLER_AXIS_TRIGGERRIGHT] : 0;
    cyc_diagnostics_note("[input] f=%ld shortcut %s from %s (pad buttons 0x%X, triggers %d/%d)",
                         s_frames_done, cyc_shortcut_key(sc), src, (unsigned)buttons, lt, rt);
}

/* ---- the loop ---- */

static void menu_nav_key(const SDL_KeyboardEvent *k)
{
#ifdef CYC_WITH_RECOMP_UI
    int in = -1;
    switch (k->keysym.scancode) {
    case SDL_SCANCODE_UP: in = RECOMP_RUNTIME_UI_INPUT_UP; break;
    case SDL_SCANCODE_DOWN: in = RECOMP_RUNTIME_UI_INPUT_DOWN; break;
    case SDL_SCANCODE_LEFT: in = RECOMP_RUNTIME_UI_INPUT_LEFT; break;
    case SDL_SCANCODE_RIGHT: in = RECOMP_RUNTIME_UI_INPUT_RIGHT; break;
    case SDL_SCANCODE_RETURN: case SDL_SCANCODE_KP_ENTER: case SDL_SCANCODE_SPACE: in = RECOMP_RUNTIME_UI_INPUT_ACCEPT; break;
    case SDL_SCANCODE_BACKSPACE: in = RECOMP_RUNTIME_UI_INPUT_BACK; break;
    case SDL_SCANCODE_ESCAPE:
        /* Escape backs out unless it is the Menu shortcut (which then closes) */
        if (s_set.bind.shortcut[CYC_SC_MENU].key != SDL_SCANCODE_ESCAPE) in = RECOMP_RUNTIME_UI_INPUT_BACK;
        break;
    default: break;
    }
    if (in >= 0) cyc_ui_nav(in, k->repeat != 0);
#else
    (void)k;
#endif
}

static void menu_nav_button(int button)
{
#ifdef CYC_WITH_RECOMP_UI
    if (s_set.bind.shortcut[CYC_SC_MENU].pad == CYC_PAD_BUTTON(button)) return;   /* the toggle */
    int in = -1;
    switch (button) {
    case SDL_CONTROLLER_BUTTON_DPAD_UP: in = RECOMP_RUNTIME_UI_INPUT_UP; break;
    case SDL_CONTROLLER_BUTTON_DPAD_DOWN: in = RECOMP_RUNTIME_UI_INPUT_DOWN; break;
    case SDL_CONTROLLER_BUTTON_DPAD_LEFT: in = RECOMP_RUNTIME_UI_INPUT_LEFT; break;
    case SDL_CONTROLLER_BUTTON_DPAD_RIGHT: in = RECOMP_RUNTIME_UI_INPUT_RIGHT; break;
    case SDL_CONTROLLER_BUTTON_A: in = RECOMP_RUNTIME_UI_INPUT_ACCEPT; break;
    case SDL_CONTROLLER_BUTTON_B: in = RECOMP_RUNTIME_UI_INPUT_BACK; break;
    default: break;
    }
    if (in >= 0) cyc_ui_nav(in, false);
#else
    (void)button;
#endif
}

static bool menu_open(void)
{
#ifdef CYC_WITH_RECOMP_UI
    return s_have_menu && cyc_ui_menu_open();
#else
    return false;
#endif
}

int cyc_sdl_main(const char *title_in, int scale)
{
    if (s_uncapped && s_exit_after <= 0) {
        fprintf(stderr, "--uncapped requires a positive --exit-after frame limit\n");
        return 2;
    }
    s_running=true;s_frames_done=(long)cyc_ring_frame;s_pres=NULL;s_tex_ok=false;s_pad_count=0;s_vpad_joy=NULL;
    /* a path names the game by its file's stem */
    char title[256];
    const char *base = title_in, *s1 = strrchr(title_in, '/'), *s2 = strrchr(title_in, '\\');
    if (s1 && s1 + 1 > base) base = s1 + 1;
    if (s2 && s2 + 1 > base) base = s2 + 1;
    snprintf(title, sizeof(title), "%s", base);
    char *dot = strrchr(title, '.');
    if (dot && dot != title && base != title_in) *dot = 0;
    SDL_SetMainReady();
    /* A hidden window never has the keyboard focus, and SDL drops controller
     * input for an unfocused application unless told otherwise. */
    if (s_hidden) SDL_SetHint(SDL_HINT_JOYSTICK_ALLOW_BACKGROUND_EVENTS, "1");
    cyc_diagnostics_note("initializing SDL video/controllers/audio");
    if (SDL_Init(SDL_INIT_VIDEO | SDL_INIT_GAMECONTROLLER | SDL_INIT_JOYSTICK | SDL_INIT_AUDIO) != 0) {
        char message[700]; snprintf(message, sizeof(message), "SDL initialization failed: %s", SDL_GetError());
        cyc_diagnostics_error("%s\n", message);
        cyc_sdl_error_box("Cannot start game", message);
        return 1;
    }
    if (!s_set_path[0]) {
        cyc_settings_default(&s_set);
        if (s_extras) {
            cyc_bindings_profile(&s_set.bind, s_extras->input_profile);
            cyc_settings_profile(&s_set, s_extras->input_profile);
        }
    }
#if NESRECOMP_DEBUG_TCP
    memset(s_key_hold, 0, sizeof s_key_hold);
    memset(s_pad_hold, 0, sizeof s_pad_hold);
    memset(s_act_hold, 0, sizeof s_act_hold);
    memset(s_game_hold, 0, sizeof s_game_hold);
    memset(s_sc_hold, 0, sizeof s_sc_hold);
#endif
    if (scale > 0) s_set.window_scale = scale;
    s_fds = cyc_is_fds();
    s_set.bind.shortcut_off = s_fds ? 0u : (1u << CYC_SC_DISK);
#ifdef CYC_DEV_UI
    s_bar = s_fds;
#endif
    int w, h;
#ifdef NESRECOMP_CYCLE_HDPACK
    s_hd_gpu=NULL;s_hd_gpu_tried=s_gpu_picture=false;
    if(hdpack_active()){w=256*hdpack_scale();h=240*hdpack_scale();}
    else
#endif
    picture(&w, &h);
    s_tex_w = w;
    s_tex_h = h;
    int win_w, win_h;
    window_size(0, &win_w, &win_h);             /* centred windows open on the first display */
    s_window_w = win_w;
    s_window_h = win_h;
    /* The launcher left SDL running, and loading the game (a whole HD pack) read
     * no window messages meanwhile. Windows keeps an object for every unread
     * controller report: at the process limit no window can be created. */
    SDL_PumpEvents();
    s_win = SDL_CreateWindow(title, SDL_WINDOWPOS_CENTERED, SDL_WINDOWPOS_CENTERED, win_w, win_h,
                             SDL_WINDOW_RESIZABLE | SDL_WINDOW_ALLOW_HIGHDPI | (s_hidden ? SDL_WINDOW_HIDDEN : 0));
    s_ren = NULL;
    if (!create_renderer() || !ensure_texture(w, h)) {
        char message[700]; snprintf(message, sizeof(message), "Could not create the game window or renderer: %s", SDL_GetError());
        cyc_diagnostics_error("%s\n", message);
        cyc_sdl_error_box("Cannot start game", message);
        SDL_Quit();
        return 1;
    }
    if (s_set.vsync)
        fprintf(stderr, "vsync %s\n", s_vsync_supported ? "available: disabled while fast-forwarding or uncapped"
                                                      : "unavailable: presenting without synchronization");
    apply_settings();
    /* Fit needs a useful initial drawable rather than feeding its native
     * boot picture back into itself forever. Only titles opting in change;
     * saved stock/fixed-aspect and fullscreen choices keep the usual path. */
    if (!s_set.fullscreen && cyc_video_mode() == NES_VIDEO_FIT &&
        s_extras && s_extras->initial_fit_width > 0) {
        int initial_w = cyc_window_initial_fit_width(cyc_video_mode(), s_extras->initial_fit_width, w, h);
        SDL_SetWindowSize(s_win, initial_w * s_set.window_scale, logical_h() * s_set.window_scale);
    }
    SDL_RendererInfo renderer = {0}; SDL_GetRendererInfo(s_ren, &renderer);
    cyc_diagnostics_note("game window ready driver=%s renderer=%s flags=%u texture=%dx%d displays=%d",
        SDL_GetCurrentVideoDriver(), renderer.name ? renderer.name : "unknown", renderer.flags, w, h, SDL_GetNumVideoDisplays());
    char clash[128];
    if (s_extras && cyc_bindings_clash(&s_set.bind, s_extras->input_profile, clash, sizeof clash))
        note("Shared key", clash);
    /* From here a width request waits for the frame boundary; Fit follows
     * the drawable from the first frame. */
    cyc_video_window_ready();
    {
        int ow = 0, oh = 0;
        SDL_GetRendererOutputSize(s_ren, &ow, &oh);
        cyc_video_window_resized(ow, oh);
    }
#ifdef CYC_WITH_RECOMP_UI
    CycUiHost host = { &s_set, s_extras, s_fds, apply_settings, save_settings, request_quit, frames_done, now_ms, title,
                       save_state_slot, load_state_slot, cyc_session_mods_provider(), s_image, state_mods_changed };
    char state_path[1200]; state_slot(state_path, sizeof(state_path));
    host.state_path = state_path;
    host.state_serialize = cyc_state_save;
    host.state_restore = restore_state_blob;
    host.states_available = states_available;
    host.frame_seconds = cyc_host_frame_seconds();
    cyc_state_ui_configure(s_set.rewind_enabled, s_set.rewind_depth, s_set.rewind_interval);
    s_have_menu = cyc_ui_init(s_win, s_ren, &host);
#endif

    /* Audio: the machine's rate is fixed for the session (netplay boots the
     * same one); the device may run at its own rate, and the bridge resamples
     * and absorbs the drift between the two clocks (see s_audio_bridge). Heard
     * frames are pushed as they finish; fast forward and the menu push nothing. */
    const int machine_rate = (int)cyc_session_audio_rate(AUDIO_RATE);
    SDL_AudioSpec want = { 0 }, have;
    want.freq = machine_rate;
    want.format = AUDIO_S16SYS;
    s_audio_channels = (int)cyc_session_audio_channels();
    want.channels = (Uint8)s_audio_channels;
    want.samples = 1024;
    want.callback = audio_callback;
    SDL_AudioDeviceID dev = SDL_OpenAudioDevice(NULL, 0, &want, &have, SDL_AUDIO_ALLOW_FREQUENCY_CHANGE);
    if (!dev) cyc_diagnostics_error("SDL audio: %s (continuing without sound)\n", SDL_GetError());
    else {
        rab_config bridge;
        rab_config_defaults(&bridge);
        bridge.delivery_profile = RECOMP_AUDIO_GENESIS;
        bridge.channels = s_audio_channels;
        bridge.source_rate = machine_rate;
        bridge.host_rate = have.freq;
        s_audio_bridge = recomp_audio_create(&bridge);
        if (!s_audio_bridge) {
            cyc_diagnostics_error("audio bridge: cannot start for %d -> %d Hz (continuing without sound)\n",
                                  machine_rate, have.freq);
            SDL_CloseAudioDevice(dev);
            dev = 0;
        }
    }
    s_audio_dev = dev;
    s_audio_rate = dev ? machine_rate : 0;
    s_audio_device_rate = dev ? have.freq : 0;
    if (dev && cyc_audio_enable(machine_rate)) SDL_PauseAudioDevice(dev, s_review_paused?1:0);
    cyc_diagnostics_note("audio device=%u driver=%s rate=%d device_rate=%d channels=%d bridge=recomp-audio-core game_controllers=%d", dev,
        SDL_GetCurrentAudioDriver() ? SDL_GetCurrentAudioDriver() : "none", s_audio_rate, s_audio_device_rate, s_audio_channels,
        SDL_NumJoysticks());
#ifdef NESRECOMP_NET
    if(cyc_net_boot()!=0)s_running=false;
    if(s_review_paused && nes_netplay_active()) {
        cyc_diagnostics_error("--paused requires offline play\n");s_running=false;
    }
#endif

    if (s_vpad_path && vpad_load(s_vpad_path)) vpad_attach();
#if NESRECOMP_DEBUG_TCP
    tcp_setup();
#endif
    open_pads();
    cyc_replay_set_config_path(s_set_path);
    cyc_replay_init(title);
#ifdef NESRECOMP_PANEL_REVIEW
    RecompReviewServer *panel = panel_start();
#endif

    char disk_hint[64];
    const double frame_seconds = cyc_host_frame_seconds();
    const Uint64 freq = SDL_GetPerformanceFrequency();
    CycFrameWait frame_wait=cyc_frame_wait_create();
    /* Optional bounded QA capture of actual frame completions; no per-frame
     * work beyond the null check in ordinary play. */
    const char *pacing_path=getenv("NESRECOMP_PACING_LOG");
    FILE *pacing_log=pacing_path&&*pacing_path?fopen(pacing_path,"wb"):NULL;
    if(pacing_log){setvbuf(pacing_log,NULL,_IOFBF,65536);fprintf(pacing_log,"frequency,%llu,seconds,%.12f\n",(unsigned long long)freq,frame_seconds);}
    const Uint64 frame_ticks = (Uint64)(frame_seconds * (double)freq);
    Uint64 next = SDL_GetPerformanceCounter();
    Uint64 fps_mark = next, shown = 0;
    const Uint64 measurement_start = next;
    const long measurement_first_frame = s_frames_done;
    uint64_t audio_samples_produced = 0, audio_samples_queued = 0;
    uint64_t native_mark = cyc_run_native_cycles;
    uint64_t cycles_mark = cyc_cycle_count();
    int frames = 0, shot = 0;
    long loops = 0;
    bool prev[CYC_SC_COUNT] = { false };
    bool hold_input = false;     /* after the menu closes: until every key is up */
    bool was_open = false;
    SDL_SetWindowTitle(s_win, title);

    while (s_running) {
#ifdef CYC_WITH_RECOMP_UI
        cyc_state_ui_configure(s_set.rewind_enabled, s_set.rewind_depth, s_set.rewind_interval);
#endif
#ifdef NESRECOMP_PANEL_REVIEW
        recomp_review_poll(panel);
        if (!s_running) break;
#endif
        vpad_tick(s_frames_done);
#if NESRECOMP_DEBUG_TCP
        cyc_tcp_poll();
        tcp_tick();
#endif
        SDL_Event ev;
        bool open = menu_open();
        while (SDL_PollEvent(&ev)) {
            /* The fullscreen chord belongs to the window, including while
             * the runtime menu is open; it must not also accept a menu row. */
            if ((ev.type == SDL_KEYDOWN || ev.type == SDL_KEYUP) &&
                ((ev.key.keysym.mod & KMOD_ALT) || s_fullscreen_chord
#if NESRECOMP_DEBUG_TCP
                 || s_key_hold[SDL_SCANCODE_LALT] || s_key_hold[SDL_SCANCODE_RALT]
#endif
                ) &&
                (ev.key.keysym.scancode == SDL_SCANCODE_RETURN || ev.key.keysym.scancode == SDL_SCANCODE_KP_ENTER))
                continue;
            trace_input(&ev, open);
#ifdef CYC_WITH_RECOMP_UI
            cyc_ui_process_event(&ev);
#endif
            if (ev.type == SDL_CONTROLLERDEVICEREMOVED ||
                (!open && !s_review_paused && (!s_pause_unfocused || s_hidden || (SDL_GetWindowFlags(s_win) & SDL_WINDOW_INPUT_FOCUS)))) {
                int player = -1;
                int device = -1;
                if (ev.type == SDL_CONTROLLERAXISMOTION || ev.type == SDL_CONTROLLERBUTTONDOWN ||
                    ev.type == SDL_CONTROLLERBUTTONUP) {
                    device = ev.type == SDL_CONTROLLERAXISMOTION ? ev.caxis.which : ev.cbutton.which;
                    CycInputFrame ef; CycInputState es;
                    read_frame(&ef); cyc_input_eval(&s_set.bind, &ef, &es);
                    for (int p = 0; p < CYC_INPUT_PLAYERS; ++p)
                        if (es.player_pad[p] >= 0 && SDL_JoystickInstanceID(SDL_GameControllerGetJoystick(s_pads[es.player_pad[p]])) == device)
                            player = p;
                }
#ifdef RECOMP_LAUNCHER_HAS_CAMERA_ZOOM
                recomp_camera_event(&ev, player == 0 ? device : -1);
#endif
#ifdef NESRECOMP_NET
                if(!nes_netplay_active())
#endif
                cyc_session_event(&ev, player);
            }
            if (ev.type == SDL_QUIT) s_running = false;
            else if(ev.type==SDL_RENDER_TARGETS_RESET || ev.type==SDL_RENDER_DEVICE_RESET){
                cyc_shader_destroy(s_shader,ev.type==SDL_RENDER_DEVICE_RESET);
                s_shader=NULL;s_shader_tried=false;
#ifdef NESRECOMP_CYCLE_HDPACK
                cyc_hd_gpu_destroy(s_hd_gpu,ev.type==SDL_RENDER_DEVICE_RESET);
                s_hd_gpu=NULL;s_hd_gpu_tried=s_gpu_picture=false;
#endif
            }
            else if (ev.type == SDL_WINDOWEVENT && (ev.window.event == SDL_WINDOWEVENT_FOCUS_LOST ||
                                                    ev.window.event == SDL_WINDOWEVENT_LEAVE)) {
                pointer_hidden(false);   /* the next drawn crosshair hides it again */
            }
            else if (ev.type == SDL_WINDOWEVENT && ev.window.event == SDL_WINDOWEVENT_SIZE_CHANGED) {
                int ow = 0, oh = 0;
                SDL_GetRendererOutputSize(s_ren, &ow, &oh);
                apply_picture_scale();
                cyc_video_window_resized(ow, oh);
            }
            else if (ev.type == SDL_CONTROLLERDEVICEADDED || ev.type == SDL_CONTROLLERDEVICEREMOVED) open_pads();
            else if (ev.type == SDL_KEYDOWN) {
#ifdef CYC_DEV_UI
                if (!ev.key.repeat
#ifdef NESRECOMP_NET
                    && !nes_netplay_active()
#endif
                    && dev_key(ev.key.keysym.scancode)) continue;
#endif
                if (open) menu_nav_key(&ev.key);
            } else if (ev.type == SDL_CONTROLLERBUTTONDOWN && open) {
                menu_nav_button(ev.cbutton.button);
            }
        }

        /* the actions */
        CycInputFrame in;
        CycInputState st;
        read_frame(&in);
        cyc_input_eval(&s_set.bind, &in, &st);
#if NESRECOMP_DEBUG_TCP
        for (int p = 0; p < CYC_INPUT_PLAYERS; ++p)            /* TCP-held actions */
            for (int b = 0; b < CYC_INPUT_BUTTONS; ++b)
                if (s_act_hold[p][b]) st.buttons[p] |= (uint8_t)(0x80 >> b);
        for (int p = 0; p < CYC_INPUT_PLAYERS; ++p)
            for (int b = 0; b < CYC_GAME_BUTTONS; ++b)
                if (s_game_hold[p][b]) st.game_buttons[p] |= 1u << b;
        for (int i = 0; i < CYC_SC_COUNT; ++i)
            if (s_sc_hold[i]) st.shortcut[i] = true;
#endif
        bool edge[CYC_SC_COUNT];
        for (int i = 0; i < CYC_SC_COUNT; ++i) {
            edge[i] = st.shortcut[i] && !prev[i];
            prev[i] = st.shortcut[i];
            if (edge[i]) trace_shortcut(i, &in);
        }
        uint64_t now = now_ms();
        if (edge[CYC_SC_MENU] && s_have_menu && !(open && !menu_open())) {
#ifdef CYC_WITH_RECOMP_UI
            cyc_ui_toggle_menu();
#endif
            printf("[cyc ui] f=%ld menu %s\n", s_frames_done, menu_open() ? "open" : "closed");
            fflush(stdout);
        }
        if (edge[CYC_SC_DISK] && s_fds) cyc_host_disk_press(now, s_frames_done);
        if (edge[CYC_SC_FULLSCREEN]) {
            s_set.fullscreen = s_set.fullscreen ? 0 : 1;
            apply_settings();
            save_settings();
        }
#ifdef CYC_WITH_RECOMP_UI
        if (s_have_menu && (edge[CYC_SC_STATE_MENU] || edge[CYC_SC_REWIND])) {
            int pw, ph; const uint32_t *pic = state_picture(&pw, &ph);
            cyc_state_ui_picture(pic, pw, ph);
            cyc_ui_open_states(edge[CYC_SC_REWIND]);
        }
#endif
        if (edge[CYC_SC_SCREENSHOT]) {
            /* screenshots/<image>_<date>_<time>.png beside the executable: one
             * per press, never overwriting an earlier session's */
            char dir[1100], name[1400], stem[512], when[32];
            int pw, ph;
            const uint32_t *pic = picture(&pw, &ph);
            const char *base = s_image, *s1 = strrchr(s_image, '/'), *s2 = strrchr(s_image, '\\');
            if (s1 && s1 + 1 > base) base = s1 + 1;
            if (s2 && s2 + 1 > base) base = s2 + 1;
            snprintf(stem, sizeof(stem), "%s", *base ? base : "game");
            char *dot = strrchr(stem, '.');
            if (dot && dot != stem) *dot = 0;
            if (!cyc_user_path(dir, sizeof(dir), "screenshots")) exe_path(dir, sizeof(dir), "screenshots");
            make_dir(dir);
            time_t t = time(NULL);
            strftime(when, sizeof(when), "%Y%m%d_%H%M%S", localtime(&t));
            snprintf(name, sizeof(name), "%s/%s_%s_%02d.png", dir, stem, when, shot++ % 100);
            if (rp_png_write_argb(name, pic, pw, ph, pw) == 0) {
                printf("saved %s\n", name);
                note("Screenshot", strrchr(name, '/') + 1);
            } else {
                note("Screenshot", "cannot write the file");
            }
        }
        open = menu_open();
        if (open) audio_silence();
        if (was_open && !open) {
            hold_input = true;
            s_zapper_release = true;
        }
        was_open = open;

        /* the toast */
        const char *toast_title = NULL, *toast_body = NULL;
        static char tt[64], tb[256];
        CycDiskToast toast;
        if (s_fds && cyc_disk_action_toast(cyc_host_disk_action(), now, &toast)) {
            cyc_binding_hint(&s_set.bind.shortcut[CYC_SC_DISK], disk_hint, sizeof(disk_hint));
            cyc_disk_toast_text(&toast, disk_hint, tt, sizeof(tt), tb, sizeof(tb));
            toast_title = tt;
            toast_body = tb;
        }
        if (!toast_title && s_note_until > now) {
            toast_title = s_note_title;
            toast_body = s_note_body;
        }
#ifdef RECOMP_LAUNCHER_HAS_CAMERA_ZOOM
        if (!toast_title && !open && recomp_camera_indicator()) {
            toast_title = recomp_camera_indicator();
            toast_body = "";
        }
#endif
        s_toast_up = toast_title != NULL;
        if (s_toast_up) {
            snprintf(s_toast_title, sizeof(s_toast_title), "%s", toast_title);
            snprintf(s_toast_body, sizeof(s_toast_body), "%s", toast_body ? toast_body : "");
        }
#ifdef CYC_WITH_RECOMP_UI
        cyc_ui_set_toast(toast_title, toast_body);
#endif

        bool inactive = s_pause_unfocused && !s_hidden && !(SDL_GetWindowFlags(s_win) & SDL_WINDOW_INPUT_FOCUS);
        bool loading = false, fast = false;
        bool online=false,replay=false;
        bool host_cost_frame = false;
        uint64_t host_wait_ns = 0;
#ifdef NESRECOMP_NET
        online=nes_netplay_active();
        if(online&&cyc_net_leaving()){s_running=false;break;}
#endif
        if (online || (!open && !inactive && (!s_review_paused || s_review_steps>0))) {
            cyc_host_window_replay(s_frames_done, st.buttons, CYC_INPUT_PLAYERS);
            cyc_host_window_game_input(st.game_buttons, CYC_INPUT_PLAYERS);
            uint8_t pad0 = st.buttons[0], pad1 = st.buttons[1];
            if (hold_input) {
                bool any_held = false;
                for (int p = 0; p < CYC_INPUT_PLAYERS; p++)
                    any_held |= st.buttons[p] != 0 || st.game_buttons[p] != 0;
                if (any_held) {
                    pad0 = pad1 = 0;
                    memset(st.buttons, 0, sizeof st.buttons);
                    memset(st.game_buttons, 0, sizeof st.game_buttons);
                }
                else hold_input = false;
            }
            pad0 = cyc_chat_frame(pad0);
            uint8_t buttons[2] = {pad0, pad1};
            const uint8_t phys[2] = {pad0, pad1};
#ifdef NESRECOMP_NET
            if(online) {
                int admit=cyc_net_admit_players(st.buttons,st.game_buttons,open||inactive||hold_input);
                if(!admit){SDL_Delay(1);continue;}
                s_frames_done=(long)cyc_ring_frame;replay=cyc_net_replaying();cyc_net_input(buttons);
                cyc_replay_suspend("online play");
            } else
#endif
            {
            cyc_host_disk_frame(now, s_frames_done);
            cyc_session_logical_input(st.buttons,CYC_INPUT_PLAYERS);
            cyc_session_game_input(st.game_buttons,CYC_INPUT_PLAYERS);
            cyc_session_input(buttons);
            cyc_set_controller(0, buttons[0]);
            cyc_set_controller(1, buttons[1]);
            zapper_mouse_frame();
            cyc_cheat_frame(s_frames_done);
            {
                /* diagnostic replay: the inputs the machine is about to consume */
                uint8_t logical[4] = {0, 0, 0, 0};
                for (int p = 0; p < CYC_INPUT_PLAYERS && p < 4; ++p) logical[p] = st.buttons[p];
                cyc_replay_set_policy(s_extras && s_extras->get_view_mode ? (uint32_t)s_extras->get_view_mode(s_extras->ctx) : 0);
                cyc_replay_frame_begin(phys, logical, buttons);
            }
            }
            cyc_audio_output_unobserved(CYC_AUDIO_UNOBSERVED_HOST,
                (fast || open || inactive || s_review_paused || !s_set.audio_enabled) &&
                !cyc_session_audio_consumers());
            /* Fast-forward presents about one frame per display period: frames
             * run well before the next present is due are not drawn. */
            s_pace_frame_start = SDL_GetPerformanceCounter();
            cyc_picture_unobserved(CYC_PICTURE_UNOBSERVED_HOST, fast && !s_uncapped &&
                s_pace_frame_start - shown < frame_ticks / 2);
            cyc_ring_host_frame_begin((uint64_t)(cyc_host_frame_seconds() * 1e9));
            host_cost_frame = true;
            cyc_session_frame_begin();
            /* The last picture's remaining in-between pictures while this
             * frame runs on the emulation thread (see ib_present). */
            const bool parallel_frame = s_ib.on && s_extras && s_extras->present &&
                s_extras->present_phase && s_extras->present_rate && s_extras->present_from_snapshot &&
                !open && !inactive && !st.shortcut[CYC_SC_FAST_FORWARD] && !s_uncapped &&
                !online && !replay;
            if (parallel_frame) cyc_zapper_state(&s_present_zapper);
            if (parallel_frame && emu_start()) {
                s_emu_frame_active = true;
                ib_present(~(Uint64)0, toast_title, toast_body);
                SDL_SemWait(s_emu_done);
                s_emu_frame_active = false;
            } else {
                cyc_run_frame();
            }
            s_ib.on = false;
            cyc_ring_host_machine_done();
            s_pace_emu_done = SDL_GetPerformanceCounter();
            cyc_session_frame_end();
            s_pace_extras_done = SDL_GetPerformanceCounter();
            cyc_replay_frame_end();
            frames++;
            cyc_host_frame_done(++s_frames_done);
            if(s_review_paused && s_review_steps>0)--s_review_steps;
#ifdef CYC_WITH_RECOMP_UI
            if (s_have_menu) {
                if (cyc_state_ui_capture_due(s_frames_done)) {
                    int pw, ph; const uint32_t *pic = state_picture(&pw, &ph);
                    cyc_state_ui_picture(pic, pw, ph);
                }
                cyc_state_ui_frame(s_frames_done);
            }
#endif
            loading = s_fds && cyc_host_frame_unpaced();
            fast = !online&&(st.shortcut[CYC_SC_FAST_FORWARD] || loading);
        }
        int16_t pcm[4096 * 2];
        size_t n;
        /* Every sample still goes through the title's and the HD pack's
         * mixers (they keep state). Heard audio goes to the bridge; anything
         * else empties it at once, so silence stays silence and nothing from
         * before is heard when sound returns. Resimulated netplay frames are
         * not heard and do not silence the live frames around them. Audio
         * never flows back into the machine. */
        const bool heard = dev && !fast && !open && !inactive && !s_review_paused && s_set.audio_enabled;
        if (!heard && !replay) audio_silence();
        while ((n = cyc_audio_read(pcm, 4096)) > 0) {
            cyc_session_audio_mix(pcm,n,(unsigned)s_audio_channels,(unsigned)s_audio_rate);
            audio_samples_produced += n;
            if (replay || !heard)
                continue;
            if (s_set.volume < 100)
                for (size_t i = 0; i < n * (size_t)s_audio_channels; ++i) pcm[i] = (int16_t)(pcm[i] * s_set.volume / 100);
            audio_push(pcm, n);
            audio_samples_queued += n;
        }
#if NESRECOMP_DEBUG_TCP
        if(s_review_step_id>=0 && !s_review_steps) {
            review_status(s_review_step_id);s_review_step_id=-1;
        }
#endif
#ifdef NESRECOMP_NET
        /* Keep audio extras inside the completed simulation tick, matching
         * the headless host and any freshly captured live-tip baseline. */
        if(online)cyc_net_finish();
#endif
        if(replay){if(host_cost_frame)cyc_ring_host_frame_end(0,true,cyc_frame_index());next=SDL_GetPerformanceCounter();continue;}

        /* Keep guest deadlines independent of the display. A late picture is
         * dropped while the next guest frame catches up; every guest frame's
         * hooks, input and audio above still run. Fast paths never block on
         * VSync. If a driver unexpectedly refuses to disable it, omit those
         * presents rather than slowing guest execution. */
        Uint64 tnow = SDL_GetPerformanceCounter();
        bool unpaced = fast || s_uncapped;
        cyc_interpolation_window(s_win);
        const bool high_refresh=s_extras && s_extras->present_phase && s_extras->present_rate;
        renderer_vsync(s_set.vsync && !unpaced && !high_refresh);
        bool present = cyc_frame_present_due(tnow, next, frame_ticks, shown,
                                             s_vsync_active, unpaced || open || inactive);
        if (present && !(unpaced && s_vsync_active) &&
            (!loading || tnow - shown >= frame_ticks)) {
            show(loading, toast_title, toast_body);
            if (s_present_out && s_present_every > 0 && loops % s_present_every == 0) present_shot(s_frames_done);
#ifdef NESRECOMP_CYCLE_HDPACK
            if(s_gpu_picture)cyc_hd_gpu_present_end(s_hd_gpu);
#endif
            /* Steady pictures: when the in-between pictures are drawn during
             * the next frame (present_from_snapshot), hold this frame's own
             * picture until one frame period after the last one, so the
             * varying time a frame takes to emulate does not move it. The
             * hold creeps 0.2 ms a frame earlier, so a slow frame's delay
             * does not stay; it never waits more than half a frame. */
            static Uint64 s_pic_due;
            const uint64_t host_present_wait_start = cyc_ring_host_clock_ns();
            const bool steady = s_extras && s_extras->present_from_snapshot && s_extras->present_rate &&
                                !s_vsync_active && !unpaced && !loading && !open && !inactive;
            /* Never hold a picture past 80% of its frame: one slow frame (a
             * goal) must not keep every later picture late. */
            if (s_pic_due > next + frame_ticks * 4 / 5) s_pic_due = next + frame_ticks * 4 / 5;
            if (steady && s_pic_due && s_pic_due < next + frame_ticks) {   /* never when running behind */
                Uint64 t = SDL_GetPerformanceCounter();
                if (t < s_pic_due && s_pic_due - t < frame_ticks / 2) {
                    Uint32 wait_ms = (Uint32)((s_pic_due - t) * 1000 / freq);
                    if (wait_ms > 1) SDL_Delay(wait_ms - 1);
                    while (SDL_GetPerformanceCounter() < s_pic_due) {}
                }
            }
            Uint64 pace_before = SDL_GetPerformanceCounter();
            SDL_RenderPresent(s_ren);
            shown = SDL_GetPerformanceCounter();
            /* from when this picture was handed over, so the hold itself adds nothing */
            s_pic_due = steady ? pace_before + frame_ticks - freq / 5000 : 0;   /* creeps 0.2 ms a frame earlier */
            host_wait_ns += cyc_ring_host_clock_ns() - host_present_wait_start;
            {
                /* CYC_PACING_LOG=FILE: when each picture is drawn and shown
                 * (ms from the frame's scheduled start), for pacing checks. */
                static FILE *pl; static bool pl_tried;
                if (!pl_tried) { const char *e = getenv("CYC_PACING_LOG"); pl_tried = true; if (e && *e) pl = fopen(e, "w"); }
                if (pl) {
                    double ms = 1000.0 / (double)freq;
                    fprintf(pl, "\n%ld frame: work %.2f present %.2f vsync %d (late %.2f emu+ib %.2f extras %.2f draw+hold %.2f) |",
                            (long)s_frames_done, (double)(pace_before - next) * ms, (double)(shown - pace_before) * ms,
                            (int)s_vsync_active,
                            (double)((long long)(s_pace_frame_start - next)) * ms,
                            (double)(s_pace_emu_done - s_pace_frame_start) * ms,
                            (double)(s_pace_extras_done - s_pace_emu_done) * ms,
                            (double)(pace_before - s_pace_extras_done) * ms);
                    fflush(pl);
                }
                cyc_pacing_log_file = pl;
            }
            /* the one point a new width applies: after this present, before the next picture */
            cyc_video_apply_pending();
        }
        loops++;
        tnow = SDL_GetPerformanceCounter();
#ifdef CYC_DEV_UI
        if (tnow - fps_mark >= freq) {
            double secs = (double)(tnow - fps_mark) / (double)freq;
            uint64_t cycles = cyc_cycle_count() - cycles_mark;
            double native_pct = cycles ? 100.0 * (double)(cyc_run_native_cycles - native_mark) / (double)cycles : 0.0;
            char t[256];
            snprintf(t, sizeof(t), "%s - %.1f%% of CPU cycles recompiled%s - %.0f fps", title, native_pct,
                     cyc_run_native ? "" : " [interpreter only, F2]", frames / secs);
            SDL_SetWindowTitle(s_win, t);
            fps_mark = tnow;
            native_mark = cyc_run_native_cycles;
            cycles_mark = cyc_cycle_count();
            frames = 0;
        }
#else
        (void)fps_mark; (void)native_mark; (void)cycles_mark; (void)frames;
#endif
        if (host_cost_frame) cyc_ring_host_frame_end(host_wait_ns,false,cyc_frame_index());
        if (s_exit_after >= 0 && s_frames_done >= s_exit_after) s_running = false;
        if(pacing_log)fprintf(pacing_log,"%ld,%llu,%llu\n",s_frames_done,(unsigned long long)SDL_GetPerformanceCounter(),(unsigned long long)shown);

        if (fast || s_uncapped) {
            next = tnow;
            continue;
        }
        next += frame_ticks;
        /* In-between pictures (cyc_host_extras.h present_rate). They are
         * presentation only and give way to the next machine frame: the
         * ones that begin before it now, the rest during it (ib_present).
         * Counted from the moment this frame's picture appeared (shown); with
         * VSync on, a present waits for the monitor, so from the frame's
         * scheduled start instead. */
        s_ib.on = false;
        if (s_extras && s_extras->present_phase && s_extras->present_rate && !open && !inactive && !loading &&
            !s_uncapped && next > tnow) {
            const Uint64 start = next - frame_ticks;
            const Uint64 origin = s_vsync_active ? start : shown;
            if (origin >= start) {
                s_ib.on = true;
                s_ib.origin = origin;
                s_ib.step = freq / s_extras->present_rate;
                s_ib.frame_ticks = frame_ticks;
                s_ib.i = 1;
                ib_present(next, toast_title, toast_body);
            }
            tnow = SDL_GetPerformanceCounter();
        }
        if (next > tnow) {
#ifdef NESRECOMP_PACING_REFERENCE
            Uint32 ms=(Uint32)((next-tnow)*1000/freq);
            if(ms>1)SDL_Delay(ms-1);
            while(SDL_GetPerformanceCounter()<next){}
#else
            cyc_frame_wait_until(&frame_wait,next,freq);
#endif
        } else if (tnow - next > freq / 4) {
            next = tnow; /* fell behind: don't try to catch up */
        }
    }

    cyc_frame_wait_destroy(&frame_wait);
    if(pacing_log)fclose(pacing_log);
    if (s_uncapped) {
        const double seconds = (double)(SDL_GetPerformanceCounter() - measurement_start) / (double)freq;
        const long completed = s_frames_done - measurement_first_frame;
        SDL_RendererInfo measured_renderer = {0};
        int window_w = 0, window_h = 0, drawable_w = 0, drawable_h = 0;
        SDL_GetRendererInfo(s_ren, &measured_renderer);
        SDL_GetWindowSize(s_win, &window_w, &window_h);
        SDL_GetRendererOutputSize(s_ren, &drawable_w, &drawable_h);
        const char *video_driver = SDL_GetCurrentVideoDriver();
        const char *audio_driver = SDL_GetCurrentAudioDriver();
        printf("window_backend: video_driver=%s renderer=%s flags=%u window_w=%d window_h=%d drawable_w=%d drawable_h=%d audio_driver=%s\n",
               video_driver ? video_driver : "none", measured_renderer.name ? measured_renderer.name : "unknown",
               measured_renderer.flags, window_w, window_h, drawable_w, drawable_h,
               audio_driver ? audio_driver : "none");
        printf("window benchmark: ppu=%s frames=%ld seconds=%.6f fps=%.3f cycles=%llu native_cycles=%llu audio_device=%u audio_enabled=%u produced_samples=%llu queued_samples=%llu\n",
               cyc_ppu_implementation(), completed, seconds, seconds > 0 ? completed / seconds : 0,
               (unsigned long long)cyc_cycle_count(), (unsigned long long)cyc_run_native_cycles,
               dev != 0, s_set.audio_enabled != 0,
               (unsigned long long)audio_samples_produced, (unsigned long long)audio_samples_queued);
        printf("native_intervals: cycles=%llu spans=%llu\n",
               (unsigned long long)hw_native_interval_cycles,
               (unsigned long long)hw_native_interval_spans);
    }
    emu_stop();
    cyc_diagnostics_note("game loop ended; releasing SDL resources");
    save_settings();
#if NESRECOMP_DEBUG_TCP
    cyc_tcp_stop();
#endif
#ifdef NESRECOMP_PANEL_REVIEW
    recomp_review_destroy(panel);
    if (panel) s_review_paused = false;
#endif
    cyc_replay_shutdown();
#ifdef CYC_WITH_RECOMP_UI
    if (s_have_menu) cyc_ui_shutdown();
#endif
    if (dev) {
        rab_stats a; bool fed; uint64_t stalls;
        audio_observe(&a, &fed, &stalls);
        cyc_diagnostics_note("audio bridge: pushed=%llu pulled=%llu underruns=%llu overflow_drops=%llu concealed=%llu/%llu stall_silences=%llu",
            (unsigned long long)a.pushed_frames, (unsigned long long)a.pulled_frames,
            (unsigned long long)a.underrun_events, (unsigned long long)a.overflow_drops,
            (unsigned long long)a.stretch_events, (unsigned long long)a.stretch_frames,
            (unsigned long long)stalls);
        SDL_CloseAudioDevice(dev);
    }
    recomp_audio_destroy(s_audio_bridge);   /* after the callback has stopped */
    s_audio_bridge = NULL;
    s_audio_fed = false;
    memset(&s_audio_past, 0, sizeof(s_audio_past));
    s_audio_stall_silences = 0;
    s_audio_dev = 0;
    s_audio_rate = 0;
    s_audio_device_rate = 0;
    for (int i = 0; i < s_pad_count; ++i) {
        SDL_GameControllerClose(s_pads[i]);s_pads[i]=NULL;
    }
    s_pad_count=0;
    if (s_vpad_joy) SDL_JoystickClose(s_vpad_joy);
    s_vpad_joy=NULL;
    free(s_vpad);s_vpad=NULL;s_vpad_count=s_vpad_next=0;
#ifdef NESRECOMP_CYCLE_HDPACK
    cyc_hd_gpu_destroy(s_hd_gpu,false);s_hd_gpu=NULL;
#endif
    cyc_shader_destroy(s_shader,false);s_shader=NULL;s_shader_tried=false;
    pointer_hidden(false);   /* the launcher and the desktop get the pointer back */
    rp_sdl2_destroy(s_pres);   /* before its renderer */
    s_pres = NULL;
    s_tex_ok = false;
    SDL_DestroyRenderer(s_ren);
    SDL_DestroyWindow(s_win);
    SDL_Quit();
#ifdef NESRECOMP_NET
    if(nes_netplay_active())return 3;
#endif
    return 0;
}
