/*
 * cyc_settings.c - config.ini for the windowed cycle host (cyc_settings.h).
 */
#include "cyc_settings.h"

#include <ctype.h>
#include <stdlib.h>
#include <string.h>
#ifdef _WIN32
#include <windows.h>
#elif defined(__APPLE__)
#include <limits.h>
#include <mach-o/dyld.h>
#include <unistd.h>
#else
#include <unistd.h>
#endif

void cyc_settings_default(CycSettings *s)
{
    memset(s, 0, sizeof(*s));
    s->window_scale = 3;
    s->fullscreen = 0;
    s->integer_scale = 1;
    s->linear_filter = 0;
    s->sharp_filter = 0;
    s->vsync = 1;
    s->audio_enabled = 1;
    s->audio_synthesis = 0;
    s->volume = 100;
    s->skip_launcher = 0;
    /* A game may start with rewind off (its snapshot slows the next frame,
     * which in-between pictures notice): -DNESRECOMP_REWIND_DEFAULT=0. */
#ifndef NESRECOMP_REWIND_DEFAULT
#define NESRECOMP_REWIND_DEFAULT 1
#endif
    s->rewind_enabled = NESRECOMP_REWIND_DEFAULT;
    s->rewind_depth = 100;
    s->rewind_interval = 4;
    s->view_mode = 0;
    s->zapper_mouse = s->zapper_crosshair = 1;
    s->hdpack_enabled = 1;
#ifdef NESRECOMP_CYCLE_HDPACK
    s->hd_resolution = 0;
#endif
    s->fds_hle = NES_FDS_HLE_ASK_NONE;
    cyc_bindings_default(&s->bind);
}

/* Whether some action already uses this key or controller binding. */
static bool binding_used(const CycBindings *b, int key, int pad) {
    for (int i = 0; i < CYC_SC_COUNT; i++)
        if ((key && b->shortcut[i].key == key) || (pad && b->shortcut[i].pad == pad)) return true;
    for (int p = 0; p < CYC_INPUT_PLAYERS; p++) {
        for (int i = 0; i < CYC_INPUT_BUTTONS; i++)
            if ((key && b->button[p][i].key == key) || (pad && b->button[p][i].pad == pad)) return true;
        for (int i = 0; i < CYC_GAME_BUTTONS; i++)
            if (key && b->game_button[p][i].key == key) return true;
    }
    return false;
}

/* A key for a game action whose default the player uses for something else. */
static int spare_key(const CycBindings *b) {
    static const char *const KEYS[] = { "F9", "F10", "Insert", "Home", "End", "PageUp", "PageDown", "Delete" };
    for (size_t i = 0; i < sizeof KEYS / sizeof *KEYS; i++) {
        int key = 0;
        if (cyc_key_parse(KEYS[i], &key) && key && !binding_used(b, key, 0)) return key;
    }
    return 0;
}

void cyc_settings_profile(CycSettings *s, const CycInputProfile *profile) {
    if (!profile || !profile->id || !strcmp(s->input_profile, profile->id)) return;
    CycBindings stock, desired;
    cyc_bindings_default(&stock); desired = stock;
    cyc_bindings_profile(&desired, profile);
    /* Migrate factory shortcut assignments once. Customized values survive. */
    for (int i = 0; i < CYC_SC_COUNT; i++)
        if (profile->shortcut_pad[i] && s->bind.shortcut[i].pad == stock.shortcut[i].pad)
            s->bind.shortcut[i].pad = desired.shortcut[i].pad;
    /* A file from before the game had actions says "none" for every one of
     * them: the host writes all bindings, and those did nothing. Give such a
     * player the game's defaults; an action whose key has another use gets a
     * spare one instead of none, which the launcher's rows show. From then on
     * the profile's name is in the file and "none" is a choice. */
    for (int i = 0; i < CYC_GAME_BUTTONS; i++) {
        bool pad_free = !binding_used(&s->bind, 0, desired.game_button[0][i].pad);
        for (int p = 0; p < CYC_INPUT_PLAYERS; p++) {
            CycBinding *have = &s->bind.game_button[p][i];
            const CycBinding *want = &desired.game_button[p][i];
            if (want->key && (!have->key || have->key == want->key)) {
                have->key = 0;
                have->key = binding_used(&s->bind, want->key, 0) ? spare_key(&s->bind) : want->key;
            }
            if (!have->pad && pad_free) have->pad = want->pad;
        }
    }
    snprintf(s->input_profile, sizeof s->input_profile, "%s", profile->id);
}

const char *cyc_settings_default_path(void)
{
    static char path[1024];
    char dir[900] = ".";
#ifdef _WIN32
    DWORD n = GetModuleFileNameA(NULL, dir, sizeof(dir));
    if (n == 0 || n >= sizeof(dir)) strcpy(dir, ".");
#elif defined(__APPLE__)
    /* macOS has no /proc: ask dyld for the executable, then resolve symlinks
     * as /proc/self/exe does. */
    char exe[PATH_MAX], real[PATH_MAX];
    uint32_t size = sizeof(exe);
    if (_NSGetExecutablePath(exe, &size) == 0 && realpath(exe, real) && strlen(real) < sizeof(dir))
        strcpy(dir, real);
#else
    /* The executable lives inside a read-only mount when launched through
     * AppImage. Keep settings and related user files beside the outer image. */
    const char *image = getenv("APPIMAGE");
    if (image && image[0] == '/' && strlen(image) < sizeof(dir)) {
        snprintf(dir, sizeof(dir), "%s", image);
    } else {
        ssize_t n = readlink("/proc/self/exe", dir, sizeof(dir) - 1);
        if (n > 0) dir[n] = 0; else strcpy(dir, ".");
    }
#endif
    char *cut = strrchr(dir, '/'), *bcut = strrchr(dir, '\\');
    if (bcut > cut) cut = bcut;
    if (cut) *cut = 0;
    snprintf(path, sizeof(path), "%s/config.ini", dir);
    return path;
}

static char *trim(char *s)
{
    while (*s && isspace((unsigned char)*s)) ++s;
    char *e = s + strlen(s);
    while (e > s && isspace((unsigned char)e[-1])) *--e = 0;
    return s;
}

static bool eq_ci(const char *a, const char *b)
{
    for (; *a && *b; ++a, ++b)
        if (tolower((unsigned char)*a) != tolower((unsigned char)*b)) return false;
    return !*a && !*b;
}

static int clampi(int v, int lo, int hi) { return v < lo ? lo : v > hi ? hi : v; }

static bool parse_int(const char *v, int *out)
{
    char *end;
    long x = strtol(v, &end, 10);
    if (end == v || *trim(end)) return false;
    *out = (int)x;
    return true;
}

#ifdef NESRECOMP_CYCLE_HDPACK
static bool parse_hd_resolution(const char *v, int *out)
{
    char *end;
    long scale = strtol(v, &end, 10);
    if (end == v || *trim(end) || scale < 0 || scale > 64 ||
        (scale && (scale & (scale - 1)))) return false;
    *out = (int)scale;
    return true;
}
#endif

typedef enum { SEC_NONE, SEC_DISPLAY, SEC_AUDIO, SEC_INPUT, SEC_LAUNCHER, SEC_FDS, SEC_KEYS, SEC_PADS, SEC_GAME, SEC_ZAPPER, SEC_NETPLAY, SEC_REWIND } Section;

bool cyc_settings_load(CycSettings *s, const char *path, FILE *log, const CycSettingsGame *game)
{
    FILE *f = fopen(path, "r");
    if (!f) return false;
    char line[1024];
    Section sec = SEC_NONE;
    int player = -1;           /* in [Keyboard.PlayerN] / [Gamepad.PlayerN]; -1: shortcuts */
    int lineno = 0;
    while (fgets(line, sizeof(line), f)) {
        ++lineno;
        char *t = trim(line);
        if (!*t || *t == '#' || *t == ';') continue;
        if (*t == '[') {
            char *end = strchr(t, ']');
            if (end) *end = 0;
            const char *name = t + 1;
            sec = SEC_NONE;
            player = -1;
            if (eq_ci(name, "Display")) sec = SEC_DISPLAY;
            else if (eq_ci(name, "Zapper")) sec = SEC_ZAPPER;
            else if (eq_ci(name, "Audio")) sec = SEC_AUDIO;
            else if (eq_ci(name, "Input")) sec = SEC_INPUT;
            else if (eq_ci(name, "Launcher")) sec = SEC_LAUNCHER;
            else if (eq_ci(name, "Netplay")) sec = SEC_NETPLAY;
            else if (eq_ci(name, "Rewind")) sec = SEC_REWIND;
            else if (eq_ci(name, "FDS")) sec = SEC_FDS;
            else if (eq_ci(name, "Game")) sec = SEC_GAME;
            else if (!strncmp(name, "Keyboard.", 9) || !strncmp(name, "Gamepad.", 8)) {
                sec = name[0] == 'K' ? SEC_KEYS : SEC_PADS;
                const char *which = strchr(name, '.') + 1;
                if (eq_ci(which, "Shortcuts")) player = -1;
                else if (!strncmp(which, "Player", 6) && which[6] >= '1' && which[6] < '1' + CYC_INPUT_PLAYERS &&
                         !which[7]) player = which[6] - '1';
                else sec = SEC_NONE;
            }
            continue;
        }
        char *eq = strchr(t, '=');
        if (!eq) continue;
        *eq = 0;
        char *key = trim(t), *val = trim(eq + 1);
        int v = 0;
        bool bad = false;
        switch (sec) {
        case SEC_DISPLAY:
            if (eq_ci(key, "WindowScale")) bad = !parse_int(val, &v) || (s->window_scale = clampi(v, 1, 8), 0);
            else if (eq_ci(key, "Fullscreen")) bad = !parse_int(val, &v) || (s->fullscreen = clampi(v, 0, 2), 0);
            else if (eq_ci(key, "IntegerScale")) bad = !parse_int(val, &v) || (s->integer_scale = v != 0, 0);
            else if (eq_ci(key, "LinearFilter")) bad = !parse_int(val, &v) || (s->linear_filter = v != 0, 0);
            else if (eq_ci(key, "SharpFilter")) bad = !parse_int(val, &v) || (s->sharp_filter = v != 0, 0);
            else if (eq_ci(key, "Shader")) {
                size_t length = strlen(val);
                if (length >= sizeof s->shader_path) bad = true;
                else memcpy(s->shader_path, val, length + 1);
            }
            else if (eq_ci(key, "VSync")) bad = !parse_int(val, &v) || (s->vsync = v != 0, 0);
            else if (eq_ci(key, "HdPackEnabled")) bad = !parse_int(val, &v) || (s->hdpack_enabled = v != 0, 0);
            else if (eq_ci(key, "HdPackDir")) snprintf(s->hdpack_dir,sizeof s->hdpack_dir,"%s",val);
#ifdef NESRECOMP_CYCLE_HDPACK
            else if (eq_ci(key, "HDResolution")) bad = !parse_hd_resolution(val, &s->hd_resolution);
#endif
            break;
        case SEC_AUDIO:
            if (eq_ci(key, "Volume")) bad = !parse_int(val, &v) || (s->volume = clampi(v, 0, 100), 0);
            else if (eq_ci(key, "Enabled")) bad = !parse_int(val, &v) || (s->audio_enabled = v != 0, 0);
            else if (eq_ci(key, "Synthesis")) {
                if (eq_ci(val, "legacy")) s->audio_synthesis = 0;
                else if (eq_ci(val, "band-limited")) s->audio_synthesis = 1;
                else bad = true;
            }
            break;
        case SEC_LAUNCHER:
            if (eq_ci(key, "SkipLauncher")) bad = !parse_int(val, &v) || (s->skip_launcher = v != 0, 0);
            break;
        case SEC_NETPLAY:
            if (eq_ci(key,"PlayerName")) snprintf(s->netplay_player_name,sizeof s->netplay_player_name,"%s",val);
            break;
        case SEC_REWIND:
            if (eq_ci(key,"Enabled")) bad = !parse_int(val,&v) || (s->rewind_enabled = v != 0, 0);
            else if (eq_ci(key,"Depth")) bad = !parse_int(val,&v) || (s->rewind_depth = clampi(v,4,240), 0);
            else if (eq_ci(key,"Interval")) bad = !parse_int(val,&v) || (s->rewind_interval = clampi(v,1,60), 0);
            break;
        case SEC_INPUT:
            if (eq_ci(key, "GameProfile")) snprintf(s->input_profile, sizeof s->input_profile, "%s", val);
            if (!strncmp(key, "Player", 6) && key[6] >= '1' && key[6] < '1' + CYC_INPUT_PLAYERS) {
                int p = key[6] - '1';
                const char *what = key + 7;
                if (eq_ci(what, "Source")) bad = !parse_int(val, &v) || (s->bind.source[p] = clampi(v, 0, 2), 0);
                else if (eq_ci(what, "Deadzone")) bad = !parse_int(val, &v) || (s->bind.deadzone[p] = clampi(v, 0, 100), 0);
                else if (eq_ci(what, "Device")) snprintf(s->bind.device[p], sizeof(s->bind.device[p]), "%s", val);
            }
            break;
        case SEC_GAME:
            if (eq_ci(key, "ViewMode")) bad = !parse_int(val, &v) || (s->view_mode = clampi(v, 0, 2), 0);
            else if (game && game->load) game->load(game->ctx, key, val);
            break;
        case SEC_ZAPPER:
            if (eq_ci(val, "true") || eq_ci(val, "on")) v = 1;
            else if (eq_ci(val, "false") || eq_ci(val, "off")) v = 0;
            else bad = !parse_int(val, &v);
            if (!bad && eq_ci(key, "Mouse")) { s->zapper_mouse = v != 0; s->zapper_keys |= 1; }
            else if (!bad && eq_ci(key, "Crosshair")) { s->zapper_crosshair = v != 0; s->zapper_keys |= 2; }
            break;
        case SEC_FDS: {
            if (eq_ci(key, "Bios")) {
                snprintf(s->fds_bios, sizeof(s->fds_bios), "%s", val);
                break;
            }
            unsigned n;
            const NesFdsHleAxis *ax = nes_fds_hle_axes(&n);
            for (unsigned i = 0; i < n; ++i) {
                if (!eq_ci(key, ax[i].key)) continue;
                int8_t *a = nes_fds_hle_ask_axis(&s->fds_hle, &ax[i]);
                if (eq_ci(val, "on") || eq_ci(val, "1")) *a = 1;
                else if (eq_ci(val, "off") || eq_ci(val, "0")) *a = 0;
                else if (eq_ci(val, "default") || !*val) *a = -1;
                else bad = true;
            }
            break;
        }
        case SEC_KEYS:
        case SEC_PADS: {
            CycBinding *target = NULL;
            if (player >= 0) {
                for (int i = 0; i < CYC_INPUT_BUTTONS; ++i)
                    if (eq_ci(key, cyc_button_key(i))) target = &s->bind.button[player][i];
                for (int i = 0; i < CYC_GAME_BUTTONS; ++i)
                    if (eq_ci(key, cyc_game_button_key(i))) target = &s->bind.game_button[player][i];
            } else {
                for (int i = 0; i < CYC_SC_COUNT; ++i)
                    if (eq_ci(key, cyc_shortcut_key(i))) target = &s->bind.shortcut[i];
            }
            if (!target) break;
            if (sec == SEC_KEYS) bad = !cyc_key_parse(val, &v) || (target->key = v, 0);
            else bad = !cyc_pad_parse(val, &v) || (target->pad = v, 0);
            break;
        }
        default: break;
        }
        if (bad && log) fprintf(log, "%s:%d: cannot read %s = %s (kept the default)\n", path, lineno, key, val);
    }
    fclose(f);
    return true;
}

bool cyc_settings_save(const CycSettings *s, const char *path, const CycSettingsGame *game)
{
    /* Written whole to a temporary file, then moved over the old one. */
    char tmp[1100];
    snprintf(tmp, sizeof(tmp), "%s.tmp", path);
    FILE *f = fopen(tmp, "w");
    if (!f) return false;
    fprintf(f, "# NESRecomp cycle-backend settings: the launcher, the in-game menu and the\n"
               "# window write this file. Keys are SDL key and controller names.\n");
    fprintf(f, "[Display]\nWindowScale = %d\nFullscreen = %d\nIntegerScale = %d\nLinearFilter = %d\nSharpFilter = %d\nVSync = %d\n",
            s->window_scale, s->fullscreen, s->integer_scale, s->linear_filter, s->sharp_filter, s->vsync);
    if (s->shader_path[0]) fprintf(f, "Shader = %s\n", s->shader_path);
    fprintf(f,"HdPackEnabled = %d\nHdPackDir = %s\n",s->hdpack_enabled,s->hdpack_dir);
#ifdef NESRECOMP_CYCLE_HDPACK
    fprintf(f, "HDResolution = %d\n", s->hd_resolution);
#endif
    fprintf(f, "[Audio]\nEnabled = %d\nVolume = %d\nSynthesis = %s\n", s->audio_enabled, s->volume,
            s->audio_synthesis == 1 ? "band-limited" : "legacy");
    fprintf(f, "[Input]\n");
    if (s->input_profile[0]) fprintf(f, "GameProfile = %s\n", s->input_profile);
    for (int p = 0; p < CYC_INPUT_PLAYERS; ++p)
        fprintf(f, "Player%dSource = %d\nPlayer%dDevice = %s\nPlayer%dDeadzone = %d\n", p + 1, s->bind.source[p], p + 1,
                s->bind.device[p], p + 1, s->bind.deadzone[p]);
    fprintf(f, "[Launcher]\nSkipLauncher = %d\n", s->skip_launcher);
    fprintf(f, "[Rewind]\nEnabled = %d\nDepth = %d\nInterval = %d\n", s->rewind_enabled, s->rewind_depth, s->rewind_interval);
    fprintf(f,"[Netplay]\nPlayerName = %s\n",s->netplay_player_name);
    fprintf(f, "[Zapper]\nMouse = %d\nCrosshair = %d\n", s->zapper_mouse, s->zapper_crosshair);
    fprintf(f, "[FDS]\n# on, off, or default (the game's own setting)\n");
    unsigned n;
    const NesFdsHleAxis *ax = nes_fds_hle_axes(&n);
    for (unsigned i = 0; i < n; ++i) {
        int8_t a = *nes_fds_hle_ask_axis((NesFdsHleAsk *)&s->fds_hle, &ax[i]);
        fprintf(f, "%s = %s\n", ax[i].key, a > 0 ? "on" : a == 0 ? "off" : "default");
    }
    fprintf(f, "# the FDS BIOS file, any name (checked by size and CRC); empty: the launcher asks for it\n"
               "Bios = %s\n", s->fds_bios);
    char text[96];
    for (int p = 0; p < CYC_INPUT_PLAYERS; ++p) {
        fprintf(f, "[Keyboard.Player%d]\n", p + 1);
        for (int i = 0; i < CYC_INPUT_BUTTONS; ++i) {
            cyc_key_text(s->bind.button[p][i].key, text, sizeof(text));
            fprintf(f, "%s = %s\n", cyc_button_key(i), text);
        }
        for (int i = 0; i < CYC_GAME_BUTTONS; ++i) {
            cyc_key_text(s->bind.game_button[p][i].key, text, sizeof(text));
            fprintf(f, "%s = %s\n", cyc_game_button_key(i), text);
        }
        fprintf(f, "[Gamepad.Player%d]\n", p + 1);
        for (int i = 0; i < CYC_INPUT_BUTTONS; ++i) {
            cyc_pad_text(s->bind.button[p][i].pad, text, sizeof(text));
            fprintf(f, "%s = %s\n", cyc_button_key(i), text);
        }
        for (int i = 0; i < CYC_GAME_BUTTONS; ++i) {
            cyc_pad_text(s->bind.game_button[p][i].pad, text, sizeof(text));
            fprintf(f, "%s = %s\n", cyc_game_button_key(i), text);
        }
    }
    fprintf(f, "[Keyboard.Shortcuts]\n");
    for (int i = 0; i < CYC_SC_COUNT; ++i) {
        cyc_key_text(s->bind.shortcut[i].key, text, sizeof(text));
        fprintf(f, "%s = %s\n", cyc_shortcut_key(i), text);
    }
    fprintf(f, "[Gamepad.Shortcuts]\n");
    for (int i = 0; i < CYC_SC_COUNT; ++i) {
        cyc_pad_text(s->bind.shortcut[i].pad, text, sizeof(text));
        fprintf(f, "%s = %s\n", cyc_shortcut_key(i), text);
    }
    fprintf(f, "[Game]\nViewMode = %d\n", s->view_mode);
    if (game && game->save) game->save(game->ctx, f);
    bool ok = fflush(f) == 0;
    ok = fclose(f) == 0 && ok;
    if (!ok) { remove(tmp); return false; }
#ifdef _WIN32
    ok = MoveFileExA(tmp, path, MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH) != 0;
#else
    ok = rename(tmp, path) == 0;
#endif
    if (!ok) remove(tmp);
    return ok;
}
