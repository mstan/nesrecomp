/*
 * cyc_host_extras.h - what a game adds to the cycle host.
 *
 * A game project passes its own sources to nesrecomp_add_cycle_game(...
 * HOST_EXTRAS <files>) and defines cyc_host_extras() there; without it the
 * host links cyc_host_extras_none.c, which returns NULL. Everything is
 * optional: leave a field NULL/0 and the host does what it does today. The
 * headless host uses the fields marked (both); the window uses all of them.
 *
 *   present      (both) The picture the window and --present-out show. Default: the engine's
 *                (cyc_render.h: the machine's 256x240 frame, or a game
 *                compositor's picture at cyc_video_width()). A game that draws
 *                everything itself returns its own ARGB8888 buffer; the width
 *                may change from frame to frame and the window follows it. It
 *                is presentation: screenshots from the window use it,
 *                headless --hash-out / --screenshot / --frame-log never do.
 *
 *   view_modes   RECOMP_RUNTIME_UI_VIEW_MODE_* bits (recomp_runtime_ui.h) the
 *                game can present; the runtime menu then shows the standard
 *                "View mode" row, and get/set_view_mode read and apply it
 *                live. The value persists in config.ini [Game] ViewMode.
 *
 *   menu_items   Extra rows for recomp-ui's runtime menu (struct
 *                RecompRuntimeUiItem, recomp_runtime_ui.h), in the game's own
 *                sections; keys must not start with "cyc.". The host routes
 *                every callback for these keys to menu_callbacks (whose
 *                context is its own). Rows need a recomp-ui build.
 *
 *   load_setting / save_settings
 *                The game's own persistent values, in config.ini [Game]: the
 *                host calls load_setting for every key of that section at
 *                start, and save_settings (write "Key = value" lines) whenever
 *                it saves.
 *
 *   power_on     (both) The machine was just powered on, before its first
 *                frame (and after mods activated): reset the game's own state.
 *
 *   frame_begin  (both) A frame is about to run (before cyc_run_frame).
 *
 *   frame_end    (both) The machine finished a frame (cyc_run_frame), before
 *                anything is presented: the place for a game's per-frame work
 *                (caches, simulation) that must happen whether or not the
 *                frame is shown. The frame's picture is already current: a
 *                cyc_render_present here composes the one the window shows
 *                next (a probe measuring the composed picture every frame).
 *
 *   options / option
 *                (both) Developer command-line options of the game's own, as
 *                "--name value" (takes_value) or "--name". The host lists them
 *                in its usage, parses them with its own, and passes each to
 *                option() once mods have activated (so an option overrides a
 *                saved mod selection); option() returns false to reject the
 *                value, which stops the program (exit 2).
 *
 *   tcp_setup    Register the game's own TCP debug commands (cyc_tcp.h
 *                cyc_tcp_register) when the window starts its server.
 */
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
/* Includes high-resolution texture packs. These are presentation dimensions;
 * the hardware picture remains 256 x 240. */
#define CYC_PRESENT_MAX_DIMENSION 8192
#define CYC_HOST_EXTRAS_HAS_NETPLAY_VALUE_POLICY 1
#ifdef __cplusplus
extern "C" {
#endif

struct RecompRuntimeUiItem;
struct RecompRuntimeUiCallbacks;
struct CycInputProfile;

typedef struct {
    const char *name;         /* "--widescreen" */
    bool        takes_value;
    const char *help;         /* one line for the usage */
} CycHostOption;

typedef struct CycHostExtras {
    void *ctx;
    const uint32_t *(*present)(void *ctx, int *width, int *height);
    unsigned view_modes;
    int  (*get_view_mode)(void *ctx);
    bool (*set_view_mode)(void *ctx, int mode);
    const struct RecompRuntimeUiItem *menu_items;
    size_t menu_item_count;
    const struct RecompRuntimeUiCallbacks *menu_callbacks;
    void (*load_setting)(void *ctx, const char *key, const char *value);
    void (*save_settings)(void *ctx, FILE *f);
    void (*power_on)(void *ctx);
    void (*frame_begin)(void *ctx);
    void (*frame_end)(void *ctx);
    const CycHostOption *options;
    size_t option_count;
    bool (*option)(void *ctx, const char *name, const char *value);
    void (*tcp_setup)(void *ctx);
    /* Final NES controller bytes, after host mapping and before latching.
     * Password prefill can drive the original input path in both hosts. */
    void (*input)(void *ctx, uint8_t buttons[2]);
    /* Window gameplay events only. event is SDL_Event; player is the zero-
     * based owner of a controller axis event, or -1. No SDL dependency here. */
    void (*event)(void *ctx, const void *event, int player);
    /* Trusted PCM/stream overlays. Produced on the emulation thread before
     * SDL queues audio or headless writes WAV; zero rate keeps host defaults. */
    unsigned audio_rate;
    void (*audio_mix)(void *ctx, int16_t *samples, size_t count);
    void (*state_loaded)(void *ctx);
    const struct CycInputProfile *input_profile; /* optional title-specific binding defaults */
    /* Optional ImGui overlay. If ui_is_open returns true, the host treats the
     * overlay as open: the game is paused, keyboard/controller navigation is
     * routed to the overlay, and cyc_ui_render calls ui_render inside the
     * ImGui frame (after NewFrame, before Render). A game that needs a dynamic
     * in-game browser but not a built-in engine slot uses this. */
    bool (*ui_is_open)(void *ctx);
    void (*ui_render)(void *ctx);
    /* Explicit permission for a title-owned value row (or standard ViewMode)
     * during an active match. NULL retains the netplay lock. Approve only
     * presentation choices that preserve the sealed simulation profile; the
     * ordinary setter still validates/applies the value. Actions, mod rows,
     * disk/FDS settings and state operations cannot use this exception. */
    bool (*menu_netplay_value_allowed)(void *ctx, const struct RecompRuntimeUiItem *item, int value);
    /* Optional initial normal-window width (in 240-row picture pixels) when
     * the active video mode is Fit. Zero preserves the picture-sized default.
     * Does not select Fit, override a saved mod/aspect choice, change the
     * saved window scale/fullscreen mode, or affect headless presentation. */
    int initial_fit_width;
    /* Pictures between machine frames (window only). With present_rate (Hz)
     * above the machine's frame rate and present_phase set, the window
     * presents again while it waits for the next machine frame, about
     * present_rate times a second, first calling present_phase with how far
     * through the frame period that picture falls (0 < phase < 1). present
     * then composes the in-between picture (a camera moved on by that
     * fraction of a frame). The machine frame's own picture is phase 0: the
     * game resets its phase when the frame ends. Nothing runs between
     * frames: input, audio and the machine are untouched. A game may change
     * present_rate at any time (the window reads it each frame); 0 is off. */
    unsigned present_rate;
    void (*present_phase)(void *ctx, double phase);
    /* The game promises that present, for an in-between picture (after a
     * present_phase), reads nothing of the machine (no cyc_render_* or
     * cyc_frame_* call): only what it copied when composing the machine
     * frame's own picture. The window then runs the next machine frame on
     * a second thread while it presents those pictures, so they stay evenly
     * spaced even when a frame takes most of its time to emulate. */
    bool present_from_snapshot;
    /* Optional image qualification for trusted, title-owned function hooks.
     * Called only when binding a selected program, before its first frame.
     * NULL keeps strict binding of every registration. An unavailable disabled
     * hook is omitted; an enabled unavailable hook is a startup error. This
     * does not restrict ordinary guarded image/RAM mods. */
    bool (*function_hook_supported)(void *ctx, const char *id);
} CycHostExtras;

const CycHostExtras *cyc_host_extras(void);

/* The host's --no-save policy also applies to game-owned password sidecars.
 * Available before the launcher opens and before power_on / option callbacks.
 * Explicit command-line passwords may still be used without loading a save. */
bool cyc_host_saves_enabled(void);

/* Multi-image builds: a game may define this hook strongly to run one
 * executable against several cartridge images whose executable regions agree.
 * `prg_hash` is the loaded payload's FNV-1a; returning true skips both identity
 * gates for that image. The compiled bytes are still verified per block
 * (NESRECOMP_NATIVE_PRG_GUARDS), so a region that differs falls back to the
 * interpreter instead of running stale native code. The default (weak)
 * definition accepts only the image that was compiled. */
bool cyc_game_image_accepted(uint32_t prg_hash);

#ifdef __cplusplus
}
#endif
