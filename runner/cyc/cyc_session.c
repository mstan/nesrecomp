/* cyc_session.c - see cyc_session.h. */
#include "cyc_session.h"
#include "cyc_diagnostics.h"
#include "cyc_core.h"
#include "cyc_ring.h"

#include "cyc_hooks.h"
#include "cyc_mod.h"
#include "cyc_render.h"
#include "cyc_replay.h"
#ifdef NESRECOMP_CYCLE_HDPACK
#include "hdpack_audio.h"
#endif

#include <stdlib.h>
#include <string.h>

#ifndef NESRECOMP_ENABLE_MODS
#define NESRECOMP_ENABLE_MODS 0
#endif
#if NESRECOMP_ENABLE_MODS
#include "../include/mod_runtime.h"
#ifndef CYC_MOD_GAME_ID
#error "a cycle game built with mods defines CYC_MOD_GAME_ID (nesrecomp_add_cycle_game)"
#endif
#ifndef CYC_MOD_ROM_CRC32
#error "a cycle game built with mods defines CYC_MOD_ROM_CRC32 (prepare_project.py)"
#endif
#endif

static const CycHostExtras *s_extras;
static bool s_extras_read;

const CycHostExtras *cyc_session_extras(void)
{
    if (!s_extras_read) {
        s_extras = cyc_host_extras();
        s_extras_read = true;
    }
    return s_extras;
}

/* ---- the game's options ---- */

typedef struct { const char *name, *value; } Taken;
static Taken  *s_taken;
static size_t  s_taken_n;

bool cyc_session_take_option(int argc, char **argv, int *i, bool *bad)
{
    const CycHostExtras *x = cyc_session_extras();
    *bad = false;
    if (!x || !x->options) return false;
    for (size_t k = 0; k < x->option_count; ++k) {
        const CycHostOption *o = &x->options[k];
        if (strcmp(argv[*i], o->name)) continue;
        const char *value = NULL;
        if (o->takes_value) {
            if (*i + 1 >= argc) { *bad = true; return true; }
            value = argv[++*i];
        }
        Taken *grown = (Taken *)realloc(s_taken, sizeof(Taken) * (s_taken_n + 1));
        if (!grown) { *bad = true; return true; }
        s_taken = grown;
        s_taken[s_taken_n].name = o->name;
        s_taken[s_taken_n].value = value;
        s_taken_n++;
        return true;
    }
    return false;
}

size_t cyc_session_taken_options(char *out, size_t cap)
{
    size_t at = 0;
    if (cap) out[0] = 0;
    for (size_t k = 0; k < s_taken_n && at + 1 < cap; ++k) {
        int n = snprintf(out + at, cap - at, "OPTION %s%s%s\n", s_taken[k].name, s_taken[k].value ? " " : "",
                         s_taken[k].value ? s_taken[k].value : "");
        if (n < 0 || (size_t)n >= cap - at) { out[at] = 0; break; }
        at += (size_t)n;
    }
    return at;
}

void cyc_session_print_options(FILE *f)
{
    const CycHostExtras *x = cyc_session_extras();
    if (!x || !x->options || !x->option_count) return;
    fprintf(f, "       game options:\n");
    for (size_t k = 0; k < x->option_count; ++k)
        fprintf(f, "         %s%s  %s\n", x->options[k].name, x->options[k].takes_value ? " VALUE" : "",
                x->options[k].help ? x->options[k].help : "");
}

/* ---- mods ---- */

#ifdef CYC_SLOWDOWN_LINES
/* Mod activation precedes cartridge power-on. Remember the choice first,
 * then apply it at the same frame boundaries as the other session options.
 * Online restores keep the timing profile settled by cyc_net. */
static bool s_reduce_slowdown, s_online;
static int s_budget_override = -1;

void cyc_session_override_budget(int lines) { s_budget_override = lines; }

static void stock_budget(void) { s_reduce_slowdown = false; }
static void extended_budget(void) { s_reduce_slowdown = true; }

NES_MOD_CONSTRUCTOR(register_slowdown)
{
    if (!nes_mod_register_reset_callback(stock_budget) ||
        !nes_mod_register_activation_plugin("nesrecomp.slowdown", extended_budget))
        fprintf(stderr, "[Mods] Could not register Reduce slowdown\n");
}

static bool apply_budget(void)
{
    unsigned lines = s_budget_override >= 0 ? (unsigned)s_budget_override :
                     s_reduce_slowdown ? CYC_SLOWDOWN_LINES : 0;
    if (cyc_extra_scanlines() == lines) return true;
    if (cyc_set_extra_scanlines(lines)) return true;
    fprintf(stderr, "[Mods] Reduce slowdown needs a compatible cartridge\n");
    return false;
}
#endif

static bool s_mods;
uint32_t cyc_session_mods_revision;   /* bumped when the mod selection is (re)activated */

bool cyc_session_mods_init(const char *root, char *err, size_t err_len)
{
#if NESRECOMP_ENABLE_MODS
    if (!root) return true;
    if (!nes_mod_runtime_initialize_c(root, CYC_MOD_GAME_ID, CYC_MOD_ROM_CRC32)) {
        snprintf(err, err_len, "cannot read the mod catalog %s: %s", root, nes_mod_runtime_last_error_c());
        return false;
    }
    s_mods = true;
    cyc_diagnostics_sync();
    cyc_diagnostics_note("mod catalog ready game=%s target_crc32=%s", CYC_MOD_GAME_ID, CYC_MOD_ROM_CRC32);
    return true;
#else
    (void)err;
    (void)err_len;
    if (root) fprintf(stderr, "[mods] this program is built without mod support; %s is not read\n", root);
    return true;
#endif
}

bool cyc_session_mods_enabled(void) { return s_mods; }

const void *cyc_session_mods_provider(void)
{
#if NESRECOMP_ENABLE_MODS
    return s_mods ? (const void *)nes_mod_runtime_launcher_provider_c() : NULL;
#else
    return NULL;
#endif
}

bool cyc_session_mods_start(const char *image_path, bool online, bool (*committed)(char *err, size_t err_len),
                            char *err, size_t err_len)
{
    cyc_diagnostics_sync();
    cyc_diagnostics_note("starting selected mod plugins");
#ifdef CYC_SLOWDOWN_LINES
    s_online = online;
#endif
#if NESRECOMP_ENABLE_MODS
    if (!s_mods) return true;
#if defined(CYC_MULTI_IMAGE)
    if (!nes_mod_runtime_retarget_c(image_path)) {
        snprintf(err, err_len, "mods: %s", nes_mod_runtime_last_error_c());
        return false;
    }
#endif
    if (!(online?nes_mod_runtime_commit_netplay_c(image_path):nes_mod_runtime_commit_c(image_path))) {
        snprintf(err, err_len, "mods: %s", nes_mod_runtime_last_error_c());
        return false;
    }
    if (committed && !committed(err, err_len)) return false;
    nes_mod_runtime_activate_plugins_c();
    cyc_replay_mods_applied();
    ++cyc_session_mods_revision;
    return true;
#else
    (void)committed;
    (void)image_path;
    (void)online;
    (void)err;
    (void)err_len;
    return true;
#endif
}

void cyc_session_mods_reapply(void)
{
    cyc_diagnostics_sync();
#if NESRECOMP_ENABLE_MODS
    if (s_mods) nes_mod_runtime_activate_plugins_c();
#ifdef CYC_SLOWDOWN_LINES
    if (s_mods && !s_online) apply_budget();
#endif
    cyc_replay_mods_applied();
#endif
    ++cyc_session_mods_revision;
}

/* ---- the run ---- */

static bool s_options_prepared;
bool cyc_session_prepare_options(void)
{
    if (s_options_prepared) return true;
    const CycHostExtras *x = cyc_session_extras();
    for (size_t k = 0; k < s_taken_n; ++k) {
        if (!x->option || !x->option(x->ctx, s_taken[k].name, s_taken[k].value)) {
            fprintf(stderr, "%s: invalid value%s%s\n", s_taken[k].name, s_taken[k].value ? " " : "",
                    s_taken[k].value ? s_taken[k].value : "");
            return false;
        }
    }
    s_options_prepared = true;
    return true;
}

bool cyc_session_start(void)
{
    if (!cyc_hooks_validate()) {
        fprintf(stderr, "[cyc hooks] a mod plugin is registered for a hook site this program does not declare; "
                        "fix game.toml [[mod_function_hook]] or the plugin\n");
        return false;
    }
    if (!cyc_session_prepare_options()) return false;
    const CycHostExtras *x = cyc_session_extras();
#ifdef CYC_SLOWDOWN_LINES
    if (s_mods && !apply_budget()) return false;
#endif
    if (x && x->power_on) x->power_on(x->ctx);
    s_options_prepared = false; /* the next boot may prepare its own offer */
    cyc_render_frame_done();
    return true;
}

uint8_t g_logical_input[4];
uint32_t g_game_input[4];
uint32_t nes_input_game_buttons(int seat) { return seat >= 1 && seat <= 4 ? g_game_input[seat-1] : 0; }
void cyc_session_game_input(const uint32_t *buttons, unsigned seats) {
    memset(g_game_input, 0, sizeof g_game_input);
    if (seats > 4) seats = 4;
    if (buttons) memcpy(g_game_input, buttons, seats * sizeof *buttons);
}
uint8_t nes_input_seat(int seat) {
    return seat >= 1 && seat <= 4 ? g_logical_input[seat-1] : 0;
}
void cyc_session_logical_input(const uint8_t *buttons, unsigned seats) {
    memset(g_logical_input,0,sizeof g_logical_input);
    if (seats>4) seats=4;
    if (buttons) memcpy(g_logical_input,buttons,seats);
}
void cyc_session_input(uint8_t buttons[2]) {
    g_logical_input[0]=buttons[0]; g_logical_input[1]=buttons[1];
    const CycHostExtras *x = cyc_session_extras();
    if (x && x->input) x->input(x->ctx, buttons);
}
void cyc_session_event(const void *event, int player) {
    const CycHostExtras *x = cyc_session_extras();
    if (x && x->event) x->event(x->ctx, event, player);
}

void cyc_session_frame_begin(void)
{
    const CycHostExtras *x = cyc_session_extras();
    if (x && x->frame_begin) x->frame_begin(x->ctx);
}

void cyc_session_frame_end(void)
{
    if (cyc_diagnostics_active()) {
        CycModRegs regs; cyc_mod_regs(&regs);
        cyc_diagnostics_frame(cyc_ring_frame, cyc_cycle_count(), regs.pc);
    }
    /* A new picture first: the game's frame_end may compose it
     * (cyc_render_present), the one the window presents next. */
    cyc_render_frame_done();
    const CycHostExtras *x = cyc_session_extras();
    if (x && x->frame_end) x->frame_end(x->ctx);
    cyc_mod_frame_end();          /* the ring's summary of the calls it made */
}

void cyc_session_state_loaded(void)
{
    const CycHostExtras *x=cyc_session_extras();
#ifdef CYC_SLOWDOWN_LINES
    if (s_mods && !s_online) apply_budget();
#endif
    if(x&&x->state_loaded)x->state_loaded(x->ctx);
    cyc_render_frame_done();
}
unsigned cyc_session_audio_rate(unsigned fallback) {
    const CycHostExtras *x=cyc_session_extras();
    return x&&x->audio_rate?x->audio_rate:fallback;
}
bool cyc_session_audio_consumers(void) {
    /* Stateful PCM overlays advance per produced sample and may be in
     * snapshots; they need every sample, heard or not. */
    const CycHostExtras *x=cyc_session_extras();
    if(x&&x->audio_mix)return true;
#ifdef NESRECOMP_CYCLE_HDPACK
    if(hdpack_audio_active())return true;
#endif
    return false;
}
unsigned cyc_session_audio_channels(void) {
#ifdef NESRECOMP_CYCLE_HDPACK
    if(hdpack_audio_stereo())return 2;
#endif
    return 1;
}
void cyc_session_audio_mix(int16_t *samples,size_t count,unsigned channels,unsigned rate) {
    const CycHostExtras *x=cyc_session_extras();
    if(x&&x->audio_mix)x->audio_mix(x->ctx,samples,count);
    if(channels==2)for(size_t i=count;i--;)samples[i*2]=samples[i*2+1]=samples[i];
#ifdef NESRECOMP_CYCLE_HDPACK
    hdpack_audio_mix(samples,count,channels,rate);
#else
    (void)rate;
#endif
}
