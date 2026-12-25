/* input_test.c - the windowed cycle host's input actions (cyc_input.h) and
 * their persistence (cyc_settings.h): defaults, the text forms of every
 * binding kind, keyboard and controller evaluation, shortcut ownership,
 * controller assignment, and a config.ini round trip (every binding changed,
 * saved, reloaded into a fresh default set, compared field by field), plus
 * damaged and foreign files. Links SDL for its key and controller names only;
 * no window or device is opened. */
#ifndef SDL_MAIN_HANDLED
#define SDL_MAIN_HANDLED
#endif
#include <SDL.h>

#include "cyc_input.h"
#include "cyc_settings.h"
#include "cyc_user_path.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static unsigned checks;
#define CHECK(x) do { ++checks; if (!(x)) { fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #x); exit(1); } } while (0)

static uint8_t keys[SDL_NUM_SCANCODES];

static CycInputFrame frame(int pads)
{
    CycInputFrame f;
    memset(&f, 0, sizeof(f));
    f.keys = keys;
    f.key_count = SDL_NUM_SCANCODES;
    f.pad_count = pads;
    return f;
}

static void text_forms(void)
{
    char t[64];
    int v;
    cyc_key_text(SDL_SCANCODE_Z, t, sizeof(t));
    CHECK(!strcmp(t, "Z") && cyc_key_parse(t, &v) && v == SDL_SCANCODE_Z);
    cyc_key_text(SDL_SCANCODE_RSHIFT, t, sizeof(t));
    CHECK(!strcmp(t, "Right Shift") && cyc_key_parse(t, &v) && v == SDL_SCANCODE_RSHIFT);
    cyc_key_text(0, t, sizeof(t));
    CHECK(!strcmp(t, "None") && cyc_key_parse(t, &v) && v == 0);
    CHECK(cyc_key_parse("rshift", &v) && v == SDL_SCANCODE_RSHIFT);       /* the runner's alias */
    CHECK(cyc_key_parse("  escape", &v) && v == SDL_SCANCODE_ESCAPE);
    CHECK(!cyc_key_parse("NoSuchKey", &v));
    /* every scancode SDL names round-trips */
    for (int sc = 1; sc < SDL_NUM_SCANCODES; ++sc) {
        const char *name = SDL_GetScancodeName((SDL_Scancode)sc);
        if (!name || !*name) continue;
        cyc_key_text(sc, t, sizeof(t));
        int back = -1;
        CHECK(cyc_key_parse(t, &back));
        CHECK(back == (int)SDL_GetScancodeFromName(name));
    }
    /* every controller button, every axis direction, chords */
    for (int b = 0; b < SDL_CONTROLLER_BUTTON_MAX; ++b) {
        cyc_pad_text(CYC_PAD_BUTTON(b), t, sizeof(t));
        CHECK(cyc_pad_parse(t, &v) && v == CYC_PAD_BUTTON(b));
    }
    for (int a = 0; a < SDL_CONTROLLER_AXIS_MAX; ++a)
        for (int pos = 0; pos < 2; ++pos) {
            cyc_pad_text(CYC_PAD_AXIS(a, pos), t, sizeof(t));
            CHECK(cyc_pad_parse(t, &v) && v == CYC_PAD_AXIS(a, pos));
        }
    uint32_t chord = (1u << SDL_CONTROLLER_BUTTON_BACK) | (1u << SDL_CONTROLLER_BUTTON_START);
    cyc_pad_text(CYC_PAD_COMBO(chord), t, sizeof(t));
    CHECK(!strcmp(t, "back+start") && cyc_pad_parse(t, &v) && v == CYC_PAD_COMBO(chord));
    CHECK(cyc_pad_parse("lefttrigger+", &v) && v == CYC_PAD_AXIS(SDL_CONTROLLER_AXIS_TRIGGERLEFT, 1));
    CHECK(cyc_pad_parse("LeftX-", &v) && v == CYC_PAD_AXIS(SDL_CONTROLLER_AXIS_LEFTX, 0));
    CHECK(cyc_pad_parse("a, b", &v) && v == CYC_PAD_BUTTON(SDL_CONTROLLER_BUTTON_A));   /* runner list: first */
    CHECK(cyc_pad_parse("a+a", &v) && v == CYC_PAD_BUTTON(SDL_CONTROLLER_BUTTON_A));     /* one button, once */
    CHECK(cyc_pad_parse("none", &v) && v == 0 && cyc_pad_parse("", &v) && v == 0);
    CHECK(!cyc_pad_parse("paddle9", &v) && !cyc_pad_parse("a+paddle9", &v) && !cyc_pad_parse("nosuchaxis+", &v));
    /* hints */
    CycBinding hb = { SDL_SCANCODE_D, CYC_PAD_BUTTON(SDL_CONTROLLER_BUTTON_LEFTSHOULDER) };
    cyc_binding_hint(&hb, t, sizeof(t));
    CHECK(!strcmp(t, "D / LB"));
    hb.key = 0;
    cyc_binding_hint(&hb, t, sizeof(t));
    CHECK(!strcmp(t, "LB"));
    hb.pad = CYC_PAD_AXIS(SDL_CONTROLLER_AXIS_TRIGGERRIGHT, 1);
    cyc_binding_hint(&hb, t, sizeof(t));
    CHECK(!strcmp(t, "RT"));
    hb.pad = 0;
    cyc_binding_hint(&hb, t, sizeof(t));
    CHECK(!strcmp(t, "DISK"));
}

static void defaults(void)
{
    CycBindings b;
    cyc_bindings_default(&b);
    CHECK(b.source[0] == 1 && b.source[1] == 2);
    CHECK(b.button[0][0].key == SDL_SCANCODE_Z && b.button[0][1].key == SDL_SCANCODE_X);
    CHECK(b.button[0][2].key == SDL_SCANCODE_BACKSLASH && b.button[0][3].key == SDL_SCANCODE_RETURN);
    CHECK(b.button[1][0].key == 0);                          /* player 2 has no keyboard layout */
    CHECK(b.shortcut[CYC_SC_DISK].key == SDL_SCANCODE_D);
    CHECK(b.shortcut[CYC_SC_DISK].pad == CYC_PAD_BUTTON(SDL_CONTROLLER_BUTTON_LEFTSHOULDER));
    CHECK(b.shortcut[CYC_SC_MENU].key == SDL_SCANCODE_ESCAPE);
    CHECK(b.shortcut[CYC_SC_STATE_MENU].key == SDL_SCANCODE_F7);
    CHECK(b.shortcut[CYC_SC_REWIND].key == SDL_SCANCODE_F8);
    /* no shortcut default collides with a controller default, a dev key (F1-F6)
     * or another shortcut */
    for (int s = 0; s < CYC_SC_COUNT; ++s) {
        const CycBinding *sb = &b.shortcut[s];
        CHECK(!(sb->key >= SDL_SCANCODE_F1 && sb->key <= SDL_SCANCODE_F6));
        for (int p = 0; p < CYC_INPUT_PLAYERS; ++p)
            for (int i = 0; i < CYC_INPUT_BUTTONS; ++i) {
                CHECK(!sb->key || sb->key != b.button[p][i].key);
                CHECK(!sb->pad || sb->pad != b.button[p][i].pad);
            }
        for (int o = 0; o < s; ++o) {
            CHECK(!sb->key || sb->key != b.shortcut[o].key);
            CHECK(!sb->pad || sb->pad != b.shortcut[o].pad);
        }
    }
}

static void evaluation(void)
{
    CycBindings b;
    cyc_bindings_default(&b);
    CycInputState st;
    memset(keys, 0, sizeof(keys));
    CycInputFrame f = frame(0);
    cyc_input_eval(&b, &f, &st);
    CHECK(!st.buttons[0] && !st.buttons[1] && st.player_pad[0] == -1 && st.player_pad[1] == -1);
    keys[SDL_SCANCODE_Z] = keys[SDL_SCANCODE_RETURN] = keys[SDL_SCANCODE_LEFT] = 1;
    cyc_input_eval(&b, &f, &st);
    CHECK(st.buttons[0] == (0x80 | 0x10 | 0x02) && st.buttons[1] == 0);
    keys[SDL_SCANCODE_RIGHT] = 1;                            /* left + right cancel */
    cyc_input_eval(&b, &f, &st);
    CHECK(st.buttons[0] == (0x80 | 0x10));
    keys[SDL_SCANCODE_UP] = keys[SDL_SCANCODE_DOWN] = 1;     /* ...and up + down */
    cyc_input_eval(&b, &f, &st);
    CHECK(st.buttons[0] == (0x80 | 0x10));
    keys[SDL_SCANCODE_DOWN] = 0;
    cyc_input_eval(&b, &f, &st);
    CHECK(st.buttons[0] == (0x80 | 0x10 | 0x08));
    memset(keys, 0, sizeof(keys));

    /* one controller: player 1 plays on it as well as the keyboard */
    f = frame(1);
    f.pad_guid[0] = "pad-a";
    f.pad_buttons[0] = (1u << SDL_CONTROLLER_BUTTON_A) | (1u << SDL_CONTROLLER_BUTTON_DPAD_UP);
    cyc_input_eval(&b, &f, &st);
    CHECK(st.player_pad[0] == 0 && st.player_pad[1] == -1);
    CHECK(st.buttons[0] == (0x80 | 0x08) && st.buttons[1] == 0);
    keys[SDL_SCANCODE_RETURN] = 1;                           /* the keyboard still counts */
    cyc_input_eval(&b, &f, &st);
    CHECK(st.buttons[0] == (0x80 | 0x10 | 0x08));
    memset(keys, 0, sizeof(keys));
    /* the left stick works the D-pad past the deadzone only */
    f.pad_buttons[0] = 0;
    f.pad_axes[0][SDL_CONTROLLER_AXIS_LEFTX] = 32767 * 29 / 100;
    cyc_input_eval(&b, &f, &st);
    CHECK(st.buttons[0] == 0);
    f.pad_axes[0][SDL_CONTROLLER_AXIS_LEFTX] = 32767 * 31 / 100;
    f.pad_axes[0][SDL_CONTROLLER_AXIS_LEFTY] = -32768;
    cyc_input_eval(&b, &f, &st);
    CHECK(st.buttons[0] == (0x01 | 0x08));
    memset(f.pad_axes, 0, sizeof(f.pad_axes));
    /* a second controller is player 2's */
    f = frame(2);
    f.pad_guid[0] = "pad-a";
    f.pad_guid[1] = "pad-b";
    f.pad_buttons[1] = 1u << SDL_CONTROLLER_BUTTON_A;
    cyc_input_eval(&b, &f, &st);
    CHECK(st.player_pad[0] == 0 && st.player_pad[1] == 1);
    CHECK(st.buttons[0] == 0 && st.buttons[1] == 0x80);
    /* player 2 naming the only controller keeps it (co-op on one pad) */
    snprintf(b.device[1], sizeof(b.device[1]), "pad-a");
    f = frame(1);
    f.pad_guid[0] = "pad-a";
    f.pad_buttons[0] = 1u << SDL_CONTROLLER_BUTTON_A;
    cyc_input_eval(&b, &f, &st);
    CHECK(st.player_pad[0] == -1 && st.player_pad[1] == 0);
    CHECK(st.buttons[0] == 0 && st.buttons[1] == 0x80);
    b.device[1][0] = 0;

    /* player 1 on a controller: its named device wins over order */
    b.source[0] = 2;
    snprintf(b.device[0], sizeof(b.device[0]), "pad-b");
    f = frame(2);
    f.pad_guid[0] = "pad-a";
    f.pad_guid[1] = "pad-b";
    f.pad_buttons[1] = 1u << SDL_CONTROLLER_BUTTON_X;        /* NES B on pad-b */
    f.pad_buttons[0] = 1u << SDL_CONTROLLER_BUTTON_START;
    cyc_input_eval(&b, &f, &st);
    CHECK(st.player_pad[0] == 1 && st.player_pad[1] == 0);
    CHECK(st.buttons[0] == 0x40 && st.buttons[1] == 0x10);
    /* a named device that is not connected: the first free one */
    snprintf(b.device[0], sizeof(b.device[0]), "gone");
    cyc_input_eval(&b, &f, &st);
    CHECK(st.player_pad[0] == 0 && st.player_pad[1] == 1);
    b.source[1] = 0;                                         /* none */
    cyc_input_eval(&b, &f, &st);
    CHECK(st.buttons[1] == 0 && st.player_pad[1] == -1);
    cyc_bindings_default(&b);

    /* shortcuts: from the keyboard and from any controller */
    f = frame(2);
    keys[SDL_SCANCODE_D] = 1;
    cyc_input_eval(&b, &f, &st);
    CHECK(st.shortcut[CYC_SC_DISK] && !st.shortcut[CYC_SC_MENU]);
    keys[SDL_SCANCODE_D] = 0;
    f.pad_buttons[1] = 1u << SDL_CONTROLLER_BUTTON_LEFTSHOULDER;   /* a pad no player reads */
    cyc_input_eval(&b, &f, &st);
    CHECK(st.shortcut[CYC_SC_DISK]);
    f.pad_buttons[1] = 0;
    f.pad_axes[0][SDL_CONTROLLER_AXIS_TRIGGERRIGHT] = 20000;
    cyc_input_eval(&b, &f, &st);
    CHECK(st.shortcut[CYC_SC_FAST_FORWARD]);
    f.pad_axes[0][SDL_CONTROLLER_AXIS_TRIGGERRIGHT] = 10000;       /* under half travel */
    cyc_input_eval(&b, &f, &st);
    CHECK(!st.shortcut[CYC_SC_FAST_FORWARD]);
    memset(f.pad_axes, 0, sizeof(f.pad_axes));

    /* a key bound to a shortcut and a button is the shortcut's */
    b.shortcut[CYC_SC_DISK].key = SDL_SCANCODE_Z;
    f = frame(0);
    keys[SDL_SCANCODE_Z] = 1;
    cyc_input_eval(&b, &f, &st);
    CHECK(st.shortcut[CYC_SC_DISK] && st.buttons[0] == 0);
    keys[SDL_SCANCODE_Z] = 0;
    /* ...and a chord's buttons are the shortcut's only while the whole chord is held */
    cyc_bindings_default(&b);
    b.shortcut[CYC_SC_MENU].pad =
        CYC_PAD_COMBO((1u << SDL_CONTROLLER_BUTTON_BACK) | (1u << SDL_CONTROLLER_BUTTON_START));
    f = frame(1);                                            /* the lone pad is player 1's */
    f.pad_buttons[0] = 1u << SDL_CONTROLLER_BUTTON_START;
    cyc_input_eval(&b, &f, &st);
    CHECK(!st.shortcut[CYC_SC_MENU] && st.buttons[0] == 0x10);
    f.pad_buttons[0] |= 1u << SDL_CONTROLLER_BUTTON_BACK;
    cyc_input_eval(&b, &f, &st);
    CHECK(st.shortcut[CYC_SC_MENU] && st.buttons[0] == 0);
    /* an axis bound to a player button */
    cyc_bindings_default(&b);
    b.button[0][0].pad = CYC_PAD_AXIS(SDL_CONTROLLER_AXIS_TRIGGERLEFT, 1);
    f = frame(1);
    f.pad_axes[0][SDL_CONTROLLER_AXIS_TRIGGERLEFT] = 30000;
    cyc_input_eval(&b, &f, &st);
    CHECK(st.buttons[0] == 0x80);
    memset(keys, 0, sizeof(keys));

    /* shortcut_off allows rebinding the DISK shortcut key */
    b.button[0][0].key = SDL_SCANCODE_D; /* remap A button to D key */
    b.shortcut_off = 1u << CYC_SC_DISK;  /* not FDS */
    keys[SDL_SCANCODE_D] = 1;
    f = frame(0);
    cyc_input_eval(&b, &f, &st);
    CHECK(st.buttons[0] & 0x80);         /* A button */
    CHECK(!st.shortcut[CYC_SC_DISK]);    /* not DISK shortcut */
    b.shortcut_off = 0;                  /* now it's FDS again */
    cyc_input_eval(&b, &f, &st);
    CHECK(st.buttons[0] == 0);           /* not A button */
    CHECK(st.shortcut[CYC_SC_DISK]);     /* DISK shortcut */
    memset(keys, 0, sizeof(keys));

    /* A cartridge must also release the reserved controller shoulder. */
    cyc_bindings_default(&b);
    b.button[0][0].pad = CYC_PAD_BUTTON(SDL_CONTROLLER_BUTTON_LEFTSHOULDER);
    f = frame(1);
    f.pad_buttons[0] = 1u << SDL_CONTROLLER_BUTTON_LEFTSHOULDER;
    b.shortcut_off = 1u << CYC_SC_DISK;
    cyc_input_eval(&b, &f, &st);
    CHECK(st.buttons[0] == 0x80);
    CHECK(!st.shortcut[CYC_SC_DISK]);
    b.shortcut_off = 0;
    cyc_input_eval(&b, &f, &st);
    CHECK(st.buttons[0] == 0);
    CHECK(st.shortcut[CYC_SC_DISK]);

    /* Suppressing Disk must not disable unrelated host shortcuts. */
    b.shortcut_off = 1u << CYC_SC_DISK;
    f.pad_buttons[0] = 0;
    keys[SDL_SCANCODE_ESCAPE] = 1;
    cyc_input_eval(&b, &f, &st);
    CHECK(st.shortcut[CYC_SC_MENU]);
    CHECK(!st.shortcut[CYC_SC_DISK]);
    memset(keys, 0, sizeof(keys));
}

typedef struct { int loads; char value[32]; } GameKeys;

static void logical_seats(void)
{
#if CYC_INPUT_PLAYERS == 4
    CycBindings b;
    CycInputState st;
    cyc_bindings_default(&b);
    CycInputFrame f = frame(4);
    const char *guids[] = {"one", "two", "three", "four"};
    const int buttons[] = {SDL_CONTROLLER_BUTTON_A, SDL_CONTROLLER_BUTTON_X,
                           SDL_CONTROLLER_BUTTON_DPAD_LEFT, SDL_CONTROLLER_BUTTON_DPAD_RIGHT};
    const uint8_t expected[] = {0x80, 0x40, 0x02, 0x01};
    for (int p = 0; p < 4; ++p) {
        b.source[p] = 2;
        snprintf(b.device[p], sizeof b.device[p], "%s", guids[p]);
        f.pad_guid[p] = guids[p];
        f.pad_buttons[p] = 1u << buttons[p];
    }
    cyc_input_eval(&b, &f, &st);
    for (int p = 0; p < 4; ++p) CHECK(st.player_pad[p] == p && st.buttons[p] == expected[p]);
    /* Enumeration order changes when devices reconnect; GUID ownership wins. */
    for (int p = 0; p < 4; ++p) {
        f.pad_guid[3-p] = guids[p];
        f.pad_buttons[3-p] = 1u << buttons[p];
    }
    cyc_input_eval(&b, &f, &st);
    for (int p = 0; p < 4; ++p) CHECK(st.player_pad[p] == 3-p && st.buttons[p] == expected[p]);
    /* With one device removed the other three retain their named ownership. */
    f.pad_count = 3;
    cyc_input_eval(&b, &f, &st);
    CHECK(st.player_pad[0] == -1 && st.buttons[0] == 0);
    for (int p = 1; p < 4; ++p) CHECK(st.player_pad[p] == 3-p && st.buttons[p] == expected[p]);
    /* Four keyboard seats may have independent bindings too. */
    f = frame(0);
    memset(keys, 0, sizeof keys);
    for (int p = 0; p < 4; ++p) {
        b.source[p] = 1;
        memset(b.button[p], 0, sizeof b.button[p]);
        b.button[p][p].key = SDL_SCANCODE_1 + p;
        keys[SDL_SCANCODE_1+p] = 1;
    }
    cyc_input_eval(&b, &f, &st);
    for (int p = 0; p < 4; ++p) CHECK(st.buttons[p] == (0x80 >> p));
    memset(keys, 0, sizeof keys);
#endif
}
static void game_load(void *ctx, const char *key, const char *value)
{
    GameKeys *g = ctx;
    if (!strcmp(key, "HudMode")) { g->loads++; snprintf(g->value, sizeof(g->value), "%s", value); }
}
static void game_save(void *ctx, FILE *f) { fprintf(f, "HudMode = %s\n", ((GameKeys *)ctx)->value); }

static void persistence(const char *dir)
{
    char path[1024];
    snprintf(path, sizeof(path), "%s/input_test_config.ini", dir);
    remove(path);
    CycSettings s, back;
    cyc_settings_default(&s);
    CHECK(!cyc_settings_load(&s, path, NULL, NULL));               /* no file: defaults stay */
    CHECK(s.hd_resolution == 0);
    CHECK(s.audio_synthesis == 0);
    /* change every field */
    s.window_scale = 5; s.fullscreen = 2; s.integer_scale = 0; s.linear_filter = 1;
    s.audio_enabled = 0; s.volume = 35; s.skip_launcher = 1;
    s.audio_synthesis = 1;
    s.rewind_enabled = 0; s.rewind_depth = 150; s.rewind_interval = 15;
    s.hdpack_enabled = 0;
    s.hd_resolution = 16;
    snprintf(s.hdpack_dir,sizeof s.hdpack_dir,"F:/HD Packs/Zelda");
    s.zapper_mouse = 0; s.zapper_crosshair = 0;
    s.fds_hle.auto_swap = 1; s.fds_hle.fast_load = 0;
    for (int p = 0; p < CYC_INPUT_PLAYERS; ++p) {
        s.bind.source[p] = p == 0 ? 2 : 0;
        snprintf(s.bind.device[p], sizeof(s.bind.device[p]), "03000000de280000ff1100000100000%d", p);
        s.bind.deadzone[p] = 12 + p;
        for (int i = 0; i < CYC_INPUT_BUTTONS; ++i) {
            s.bind.button[p][i].key = SDL_SCANCODE_A + i + p * 8;
            s.bind.button[p][i].pad = i % 3 == 0 ? CYC_PAD_BUTTON(i + p)
                                    : i % 3 == 1 ? CYC_PAD_AXIS(i % 6, p)
                                                 : CYC_PAD_COMBO((1u << i) | (1u << (i + 3)));
        }
    }
    for (int i = 0; i < CYC_SC_COUNT; ++i) {
        s.bind.shortcut[i].key = SDL_SCANCODE_F1 + i;
        s.bind.shortcut[i].pad = i == 2 ? 0 : CYC_PAD_BUTTON(SDL_CONTROLLER_BUTTON_Y + i);
    }
    CHECK(cyc_settings_save(&s, path, NULL));
    cyc_settings_default(&back);
    CHECK(cyc_settings_load(&back, path, stderr, NULL));
    CHECK(back.window_scale == 5 && back.fullscreen == 2 && back.integer_scale == 0 && back.linear_filter == 1);
    CHECK(back.audio_enabled == 0 && back.volume == 35 && back.skip_launcher == 1);
    CHECK(back.audio_synthesis == 1);
    CHECK(back.rewind_enabled == 0 && back.rewind_depth == 150 && back.rewind_interval == 15);
    CHECK(!back.hdpack_enabled && !strcmp(back.hdpack_dir,s.hdpack_dir));
    CHECK(back.hd_resolution == 16);
    CHECK(!back.zapper_mouse && !back.zapper_crosshair && back.zapper_keys == 3);
    /* A cartridge-only tree has no disk settings to save (common/nes_fds_hle.h). */
    unsigned disk_axes;
    nes_fds_hle_axes(&disk_axes);
    CHECK(!disk_axes || (back.fds_hle.auto_swap == 1 && back.fds_hle.fast_load == 0));
    CHECK(!memcmp(&back.bind, &s.bind, sizeof(s.bind)));
    /* the file is what a person can read and edit */
    FILE *f = fopen(path, "r");
    char all[8192];
    size_t n = fread(all, 1, sizeof(all) - 1, f);
    fclose(f);
    all[n] = 0;
    CHECK(strstr(all, "[Keyboard.Shortcuts]\ndisk = F1\n"));
    CHECK(strstr(all, "[Gamepad.Shortcuts]\ndisk = y\n"));
    CHECK(strstr(all, "[FDS]") && (!disk_axes || (strstr(all, "AutoSwap = on\n") && strstr(all, "FastLoad = off\n"))));
    /* "default" goes back to saying nothing */
    s.fds_hle = NES_FDS_HLE_ASK_NONE;
    CHECK(cyc_settings_save(&s, path, NULL));
    cyc_settings_default(&back);
    back.fds_hle.auto_swap = 1;
    cyc_settings_load(&back, path, NULL, NULL);
    CHECK(!disk_axes || (back.fds_hle.auto_swap == -1 && back.fds_hle.fast_load == -1));

    /* a game's view mode and its own [Game] keys round-trip through its hooks */
    s.view_mode = 2;
    GameKeys gk = { 0 };
    snprintf(gk.value, sizeof(gk.value), "wide");
    CycSettingsGame game = { &gk, game_load, game_save };
    CHECK(cyc_settings_save(&s, path, &game));
    GameKeys gk2 = { 0 };
    CycSettingsGame game2 = { &gk2, game_load, game_save };
    cyc_settings_default(&back);
    CHECK(cyc_settings_load(&back, path, stderr, &game2));
    CHECK(back.view_mode == 2 && gk2.loads == 1 && !strcmp(gk2.value, "wide"));
    CHECK(!memcmp(&back.bind, &s.bind, sizeof(s.bind)));      /* the game's keys disturbed nothing */

    /* damaged values keep their defaults and are reported; unknown sections
     * and keys are ignored; the runner's keybinds.ini names parse */
    f = fopen(path, "w");
    fputs("[Display]\nWindowScale = lots\nFullscreen = 9\nHDResolution = 3\n[Unknown]\nx = y\n"
          "[Keyboard.Player1]\na = NoSuchKey\nb = rshift\n[Gamepad.Player1]\nstart = a, b\nup = paddle9\n"
          "[Keyboard.Player7]\na = Q\n[FDS]\nAutoSwap = maybe\nFastLoad = on\n"
          "[Zapper]\nMouse = false\nCrosshair = true\n"
          "[Rewind]\nEnabled = lots\nDepth = 900\nInterval = -3\n"
          "[Keyboard.Shortcuts]\nsave_state = F8\nload_state = F9\n", f);
    fclose(f);
    char logpath[1024];
    snprintf(logpath, sizeof(logpath), "%s/input_test_log.txt", dir);
    FILE *log = fopen(logpath, "w");
    cyc_settings_default(&back);
    CHECK(cyc_settings_load(&back, path, log, NULL));
    fclose(log);
    CycSettings d;
    cyc_settings_default(&d);
    CHECK(back.window_scale == d.window_scale && back.fullscreen == 2);         /* clamped */
    CHECK(back.hd_resolution == 0);
    CHECK(back.bind.button[0][0].key == d.bind.button[0][0].key);             /* kept */
    CHECK(back.bind.button[0][1].key == SDL_SCANCODE_RSHIFT);
    CHECK(back.bind.button[0][3].pad == CYC_PAD_BUTTON(SDL_CONTROLLER_BUTTON_A));
    CHECK(back.bind.button[0][4].pad == d.bind.button[0][4].pad);
    CHECK(!disk_axes || (back.fds_hle.auto_swap == -1 && back.fds_hle.fast_load == 1));
    CHECK(!back.zapper_mouse && back.zapper_crosshair && back.zapper_keys == 3);
    CHECK(back.rewind_enabled == 1 && back.rewind_depth == 240 && back.rewind_interval == 1);
    CHECK(back.bind.shortcut[CYC_SC_STATE_MENU].key == SDL_SCANCODE_F7);
    CHECK(back.bind.shortcut[CYC_SC_REWIND].key == SDL_SCANCODE_F8);
    log = fopen(logpath, "r");
    n = fread(all, 1, sizeof(all) - 1, log);
    fclose(log);
    all[n] = 0;
    CHECK(strstr(all, "WindowScale = lots") && strstr(all, "a = NoSuchKey") && strstr(all, "up = paddle9") &&
          (!disk_axes || strstr(all, "AutoSwap = maybe")) && strstr(all, "HDResolution = 3"));
    /* Every advertised HD scale persists; invalid values keep an existing choice. */
    const int hd_scales[] = {0, 1, 2, 4, 8, 16, 32, 64};
    for (size_t i = 0; i < sizeof(hd_scales) / sizeof(hd_scales[0]); ++i) {
        s.hd_resolution = hd_scales[i];
        CHECK(cyc_settings_save(&s, path, NULL));
        cyc_settings_default(&back);
        CHECK(cyc_settings_load(&back, path, NULL, NULL));
        CHECK(back.hd_resolution == hd_scales[i]);
    }
    const char *const invalid_hd_scales[] = {"-1", "3", "65", "16x", "4294967360"};
    for (size_t i = 0; i < sizeof(invalid_hd_scales) / sizeof(invalid_hd_scales[0]); ++i) {
        f = fopen(path, "w");
        fprintf(f, "[Display]\nHDResolution = %s\n", invalid_hd_scales[i]);
        fclose(f);
        back.hd_resolution = 16;
        CHECK(cyc_settings_load(&back, path, NULL, NULL));
        CHECK(back.hd_resolution == 16);
    }
    remove(path);
    remove(logpath);
}

static void game_actions(const char *dir)
{
    static const CycInputProfile profile = {
        "test-actions", {"Previous", "Next"}, {"Q", NULL},
        {"leftshoulder", "rightshoulder"}, {"none", "leftstick+rightstick"}
    };
    CycBindings b; cyc_bindings_default(&b);
    for (int p = 0; p < CYC_INPUT_PLAYERS; p++) for (int i = 0; i < CYC_GAME_BUTTONS; i++)
        CHECK(b.game_button[p][i].key == 0 && b.game_button[p][i].pad == 0);
    cyc_bindings_profile(&b, &profile);
    uint8_t keys[SDL_NUM_SCANCODES] = {0};
    CycInputFrame f = {0}; f.keys = keys; f.key_count = SDL_NUM_SCANCODES; f.pad_count = 2;
    f.pad_buttons[0] = (1u << SDL_CONTROLLER_BUTTON_LEFTSHOULDER) | (1u << SDL_CONTROLLER_BUTTON_A);
    f.pad_buttons[1] = 1u << SDL_CONTROLLER_BUTTON_RIGHTSHOULDER;
    CycInputState s; cyc_input_eval(&b, &f, &s);
    CHECK(s.buttons[0] == 0x80 && s.buttons[1] == 0);
    CHECK(s.game_buttons[0] == CYC_GAME_L && s.game_buttons[1] == CYC_GAME_R);
    CHECK(!s.shortcut[CYC_SC_DISK] && !s.shortcut[CYC_SC_MENU]);
    f.pad_buttons[0] = (1u << SDL_CONTROLLER_BUTTON_LEFTSHOULDER) | (1u << SDL_CONTROLLER_BUTTON_RIGHTSHOULDER);
    cyc_input_eval(&b, &f, &s); CHECK(s.game_buttons[0] == (CYC_GAME_L | CYC_GAME_R));
    f.pad_buttons[0] = (1u << SDL_CONTROLLER_BUTTON_LEFTSTICK) | (1u << SDL_CONTROLLER_BUTTON_RIGHTSTICK);
    cyc_input_eval(&b, &f, &s); CHECK(s.shortcut[CYC_SC_MENU] && !s.game_buttons[0]);
    f.pad_buttons[0] = 0; keys[SDL_SCANCODE_Q] = 1;
    cyc_input_eval(&b, &f, &s); CHECK(s.game_buttons[0] == CYC_GAME_L);
    b.shortcut[CYC_SC_MENU].key = SDL_SCANCODE_Q;
    cyc_input_eval(&b, &f, &s); CHECK(s.shortcut[CYC_SC_MENU] && !s.game_buttons[0]);
    char path[1024]; snprintf(path, sizeof path, "%s/game-actions.ini", dir);
    FILE *file = fopen(path, "w"); CHECK(file != NULL);
    /* Written before the game had actions: every one of them says none. */
    fputs("[Gamepad.Shortcuts]\nmenu = rightshoulder\ndisk = leftshoulder\n[Keyboard.Player1]\nl = None\n"
          "[Gamepad.Player1]\nl = none\nr = none\n", file); fclose(file);
    CycSettings settings; cyc_settings_default(&settings); cyc_bindings_profile(&settings.bind, &profile);
    CHECK(cyc_settings_load(&settings, path, NULL, NULL));
    cyc_settings_profile(&settings, &profile);
    CHECK(settings.bind.shortcut[CYC_SC_MENU].pad == CYC_PAD_COMBO((1u << SDL_CONTROLLER_BUTTON_LEFTSTICK) | (1u << SDL_CONTROLLER_BUTTON_RIGHTSTICK)));
    CHECK(settings.bind.shortcut[CYC_SC_DISK].pad == 0);
    CHECK(settings.bind.game_button[0][0].key == SDL_SCANCODE_Q);
    CHECK(settings.bind.game_button[0][0].pad == CYC_PAD_BUTTON(SDL_CONTROLLER_BUTTON_LEFTSHOULDER));
    CHECK(settings.bind.game_button[0][1].pad == CYC_PAD_BUTTON(SDL_CONTROLLER_BUTTON_RIGHTSHOULDER));
    settings.bind.game_button[0][1].pad = 0;    /* now the player's choice: it stays */
    settings.bind.shortcut[CYC_SC_MENU].pad = CYC_PAD_BUTTON(SDL_CONTROLLER_BUTTON_START);
    CHECK(cyc_settings_save(&settings, path, NULL));
    CycSettings back; cyc_settings_default(&back); cyc_bindings_profile(&back.bind, &profile);
    CHECK(cyc_settings_load(&back, path, NULL, NULL)); cyc_settings_profile(&back, &profile);
    CHECK(back.bind.shortcut[CYC_SC_MENU].pad == settings.bind.shortcut[CYC_SC_MENU].pad);
    CHECK(back.bind.game_button[0][0].key == SDL_SCANCODE_Q && back.bind.game_button[0][1].pad == 0);
    CHECK(!strcmp(back.input_profile, profile.id));
    /* A key or button the player already uses is never taken over. */
    cyc_settings_default(&back);
    back.bind.button[0][0].key = SDL_SCANCODE_Q;
    back.bind.shortcut[CYC_SC_SCREENSHOT].pad = CYC_PAD_BUTTON(SDL_CONTROLLER_BUTTON_LEFTSHOULDER);
    cyc_settings_profile(&back, &profile);
    CHECK(back.bind.game_button[0][0].key == SDL_SCANCODE_F9 && back.bind.game_button[0][0].pad == 0);
    char clash[128];
    CHECK(!cyc_bindings_clash(&back.bind, &profile, clash, sizeof clash));
    /* The same with the default applied first, as a file without the line leaves it. */
    cyc_settings_default(&back); cyc_bindings_profile(&back.bind, &profile);
    back.bind.shortcut[CYC_SC_SCREENSHOT].key = SDL_SCANCODE_Q;
    back.bind.shortcut[CYC_SC_REWIND].key = SDL_SCANCODE_F9;
    cyc_settings_profile(&back, &profile);
    CHECK(back.bind.game_button[0][0].key == SDL_SCANCODE_F10);
    CHECK(back.bind.shortcut[CYC_SC_SCREENSHOT].key == SDL_SCANCODE_Q);
    /* The action's key works whatever the player's NES buttons come from. */
    for (int source = 0; source <= 2; source++) {
        back.bind.source[0] = source;
        memset(keys, 0, sizeof keys); f.pad_buttons[0] = f.pad_buttons[1] = 0;
        keys[SDL_SCANCODE_F10] = keys[SDL_SCANCODE_Z] = 1;
        cyc_input_eval(&back.bind, &f, &s);
        CHECK(s.game_buttons[0] == CYC_GAME_L && !s.game_buttons[1]);
        CHECK(s.buttons[0] == (source == 1 ? 0x80 : 0));
    }
    /* Given to a shortcut later on, it is the shortcut's, and the player hears so. */
    back.bind.shortcut[CYC_SC_REWIND].key = SDL_SCANCODE_F10;
    cyc_input_eval(&back.bind, &f, &s);
    CHECK(s.shortcut[CYC_SC_REWIND] && !s.game_buttons[0]);
    CHECK(cyc_bindings_clash(&back.bind, &profile, clash, sizeof clash));
    CHECK(strstr(clash, "F10") && strstr(clash, "Previous"));
    remove(path);
}

static void fullscreen_chord(void)
{
    CycBindings b; cyc_bindings_default(&b);
    CycInputFrame f = frame(0); CycInputState out;
    b.source[1] = 1; b.button[1][3].key = SDL_SCANCODE_RETURN;
    const int alts[] = {SDL_SCANCODE_LALT, SDL_SCANCODE_RALT};
    const int enters[] = {SDL_SCANCODE_RETURN, SDL_SCANCODE_KP_ENTER};
    for (int a = 0; a < 2; a++) for (int e = 0; e < 2; e++) {
        memset(keys, 0, sizeof keys); keys[alts[a]] = keys[enters[e]] = 1;
        b.button[0][3].key = enters[e];
        cyc_input_eval(&b, &f, &out);
        CHECK(out.shortcut[CYC_SC_FULLSCREEN]);
        CHECK(!(out.buttons[0] & 0x10) && !(out.buttons[1] & 0x10));
        keys[alts[a]] = 0; cyc_input_eval(&b, &f, &out);
        CHECK(!out.shortcut[CYC_SC_FULLSCREEN] && (out.buttons[0] & 0x10));
    }
    memset(keys, 0, sizeof keys);
    keys[b.shortcut[CYC_SC_FULLSCREEN].key] = 1;
    cyc_input_eval(&b, &f, &out); CHECK(out.shortcut[CYC_SC_FULLSCREEN]);
    memset(keys, 0, sizeof keys);
}

static void settings_location(void)
{
#if !defined(_WIN32) && !defined(__APPLE__)
    const char *image = getenv("APPIMAGE");
    char *saved = image ? strdup(image) : NULL;
    char ordinary[1024];
    unsetenv("APPIMAGE");
    snprintf(ordinary, sizeof(ordinary), "%s", cyc_settings_default_path());
    setenv("APPIMAGE", "/tmp/NES game/My Game.AppImage", 1);
    CHECK(!strcmp(cyc_settings_default_path(), "/tmp/NES game/config.ini"));
    /* States, screenshots and the rest go beside config.ini, not into the mount. */
    char user[64], tight[8];
    CHECK(cyc_user_path(user, sizeof(user), "saves") && !strcmp(user, "/tmp/NES game/saves"));
    CHECK(!cyc_user_path(tight, sizeof(tight), "saves") && !tight[0]);
    setenv("APPIMAGE", "relative.AppImage", 1);
    CHECK(!strcmp(cyc_settings_default_path(), ordinary));
    setenv("APPIMAGE", "", 1);
    CHECK(!strcmp(cyc_settings_default_path(), ordinary));
    if (saved) { setenv("APPIMAGE", saved, 1); free(saved); }
    else unsetenv("APPIMAGE");
#endif
}

int main(int argc, char **argv)
{
    settings_location();
    text_forms();
    defaults();
    evaluation();
    fullscreen_chord();
    logical_seats();
    persistence(argc > 1 ? argv[1] : ".");
    game_actions(argc > 1 ? argv[1] : ".");
    printf("input_test: %u checks passed\n", checks);
    return 0;
}
