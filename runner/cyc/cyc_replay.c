/* cyc_replay.c - always-on diagnostic replay recording; see cyc_replay.h.
 *
 * Threading: the emulation thread formats a few hundred bytes per frame and
 * copies them (and, at a segment's start, one save state) into a fixed
 * single-producer / single-consumer byte queue. One writer thread owns every
 * file. The queue never grows and the producer never waits: a full queue or a
 * failed write sets a sticky error, recording stops with a logged reason, and
 * the game runs on. The queue, the writer, segment numbering, retention and
 * eviction are recomp-diagnostics-core's DiagnosticSession (session_c.h,
 * streaming Hashed64 profile, stop on overflow); this module decides when a
 * segment starts and writes its header and rows.
 *
 * Without SDL (headless-only builds) there is no thread to write with, so the
 * module compiles to hooks that do nothing.
 */
#include "cyc_replay.h"
#include "logical_input.h"

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ---- the Mods feature "Replay capture" (cyc_replay.h, Mods control) ----
 * Every program built with mods carries the framework package
 * CYC_REPLAY_MOD_PACKAGE (staged beside the executable by project.cmake) whose
 * feature is on by default. The trusted plugin below is what the committed plan
 * activates: the reset callback runs first on every activation pass, so a plan
 * without the feature leaves it off. cyc_replay_mods_applied() snapshots the
 * result once per (re)activation; the frame loop only reads the snapshot. */
#ifndef NESRECOMP_ENABLE_MODS
#define NESRECOMP_ENABLE_MODS 0
#endif
#if NESRECOMP_ENABLE_MODS
#include "../include/mod_runtime.h"
#include "cyc_session.h"
static volatile int s_plan_has_feature;   /* the committed plan activated the plugin */
static void replay_plan_reset(void) { s_plan_has_feature = 0; }
static void replay_plan_activate(void) { s_plan_has_feature = 1; }
NES_MOD_CONSTRUCTOR(register_replay_capture)
{
    nes_mod_register_reset_callback(replay_plan_reset);
    nes_mod_register_activation_plugin(CYC_REPLAY_MOD_PLUGIN, replay_plan_activate);
}
#endif
/* False: the player's Mods selection (a catalog that carries the feature) turned recording off. */
static volatile int s_mod_allows = 1;
void cyc_replay_mods_applied(void)
{
#if NESRECOMP_ENABLE_MODS
    s_mod_allows = !cyc_session_mods_enabled() ||
                   !nes_mod_feature_present(CYC_REPLAY_MOD_PACKAGE, CYC_REPLAY_MOD_FEATURE) || s_plan_has_feature;
#endif
}

#ifndef CYC_WITH_SDL

void cyc_replay_set_config_path(const char *path) { (void)path; }
bool cyc_replay_init(const char *title) { (void)title; return false; }
void cyc_replay_set_policy(uint32_t digest) { (void)digest; }
void cyc_replay_frame_begin(const uint8_t phys[2], const uint8_t logical[4], const uint8_t final_pads[2])
{ (void)phys; (void)logical; (void)final_pads; }
void cyc_replay_frame_end(void) {}
void cyc_replay_suspend(const char *why) { (void)why; }
void cyc_replay_shutdown(void) {}
bool cyc_replay_active(void) { return false; }
const char *cyc_replay_path(void) { return ""; }
bool cyc_replay_report(const uint32_t *pixels, unsigned width, unsigned height, const char *text, char *out, size_t out_size)
{ (void)pixels; (void)width; (void)height; (void)text; (void)out; (void)out_size; return false; }

#else

#include <SDL.h>
#include <errno.h>
#include <time.h>

#include "cyc_core.h"
#include "cyc_diagnostics.h"
#include "cyc_host.h"
#include "cyc_recomp.h"
#include "cyc_ring.h"
#include "cyc_run.h"
#include "cyc_session.h"
#include "cyc_settings.h"
#include "cyc_state.h"
#include "cyc_trace.h"
#include "cyc_video.h"

#ifdef _WIN32
#include <process.h>
#define replay_pid() ((long)_getpid())
#else
#include <unistd.h>
#define replay_pid() ((long)getpid())
#endif

/* ------------------------------------------------------------------------- */
/* The session: recomp-diagnostics-core's DiagnosticSession (session_c.h)     */
/* ------------------------------------------------------------------------- */

/* Numbered segments <dir>/<stem>-NNNNNN.cycreplay with their .state file and
 * sidecars, retention by count and checkpoint bytes, eviction of the oldest,
 * the bounded writer thread and stop-on-overflow all belong to the shared
 * session (streaming Hashed64 profile). This module decides when a segment
 * starts and what its header and rows say. */
#include "recomp_diagnostics/session_c.h"

/* ------------------------------------------------------------------------- */
/* The recorder                                                              */
/* ------------------------------------------------------------------------- */

enum {
    WHY_FIRST = 1, WHY_CAP, WHY_SKIP, WHY_LOAD, WHY_SETTINGS, WHY_RESUME,
};
static const char *const WHY_NAME[] = { "", "start", "segment length", "frames skipped or machine replaced",
                                         "save state loaded", "settings changed", "recording resumed" };

#define EV_CAP (256u * 1024u)

static struct {
    bool enabled, failed, started, suspended, mod_paused;   /* enabled: armed (not forced off by the environment) */
    RecompDiagSession *session;
    char stem[1300], name[200], dir[1100], recovery[1320], title[64], path[1600];
    unsigned oldest_seen;              /* the oldest segment not yet reported evicted */
    unsigned segment_frames;
    size_t limit;
    bool recording;
    uint32_t next_frame;
    uint64_t last_cycles;
    uint32_t seen_loads, seen_hle, seen_mods, seen_policy, policy;
    int seen_mode, seen_width, seen_draw_w, seen_draw_h;
    bool zapper_valid, first_row;   /* first_row: the segment's first input row comes next */
    int zapx, zapy, zaptrig;
    char *ev;
    size_t ev_len;
    bool ev_overflow;
    bool pending_hash;
    uint32_t pending_frame;
    /* what recording costs the emulation thread (reported at exit) */
    uint64_t t_begin, t_end, t_open, t_open_worst;
    uint64_t frames, opens;
} S;

bool cyc_replay_active(void) { return S.recording && !S.failed && !S.suspended && !S.mod_paused; }
const char *cyc_replay_path(void) { return S.recording ? S.path : ""; }
void cyc_replay_set_policy(uint32_t digest) { S.policy = digest; }

static unsigned segment_number(void) { return S.session ? recomp_diag_session_segment(S.session) : 0; }

static void ring_event(unsigned code, uint32_t value, uint32_t frame)
{
    cyc_ring_push_len(CYC_EV_REPLAY, (uint16_t)code, value, frame);
}

static void stop_recording(const char *why)
{
    if (S.failed) return;
    S.failed = true;
    S.recording = false;
    fprintf(stderr, "[replay] recording stopped: %s\n", why ? why : "unknown error");
    fflush(stderr);
    cyc_diagnostics_error("[replay] recording stopped: %s\n", why ? why : "unknown error");
    ring_event(CYC_REPLAY_EV_FAILED, segment_number(), cyc_ring_frame);
}

static bool check_writer(void)
{
    if (!recomp_diag_session_recording(S.session)) {
        const char *e = recomp_diag_session_error(S.session);
        stop_recording(e ? e : "the replay session stopped");
    }
    return !S.failed;
}

static bool line(const char *text)
{
    return recomp_diag_session_line(S.session, text);
}

/* The session evicts the oldest segments as new ones and their checkpoints
 * arrive; report each one it removed to the event ring. */
static void note_evictions(void)
{
    unsigned oldest = recomp_diag_session_oldest_segment(S.session);
    for (; S.oldest_seen < oldest; ++S.oldest_seen) ring_event(CYC_REPLAY_EV_EVICT, S.oldest_seen, cyc_ring_frame);
}

/* ---- notes from the machine's callers ---- */

static void ev_append(const char *fmt, ...)
{
    if (!S.ev || S.ev_overflow) return;
    char buf[96];
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    if (n <= 0 || (size_t)n >= sizeof(buf)) return;
    if (S.ev_len + (size_t)n > EV_CAP) { S.ev_overflow = true; return; }
    memcpy(S.ev + S.ev_len, buf, (size_t)n);
    S.ev_len += (size_t)n;
    S.ev[S.ev_len] = 0;
}

static void on_cheat(uint16_t addr, uint8_t value)
{
    if (S.recording) ev_append("P %u %04X %02X\n", (unsigned)cyc_ring_frame, addr, value);
}

static void on_drive(char action, unsigned side)
{
    if (!S.recording) return;
    if (action == 'E') ev_append("D %u E\n", (unsigned)cyc_ring_frame);
    else ev_append("D %u I %u\n", (unsigned)cyc_ring_frame, side);
}

/* ---- where the files go ---- */

/* A folder named by the environment, beside the executable, or the per-user
 * one, whichever can be written first (UTF-8, absolute, forward slashes). */
static bool choose_directory(char *out, size_t n)
{
    char tmp[1300];
    if (recomp_diag_getenv("NESRECOMP_REPLAY_DIR", tmp, sizeof(tmp))) return recomp_diag_prepare_folder(tmp, out, n);
    if (recomp_diag_getenv("NESRECOMP_DIAGNOSTICS_DIR", tmp, sizeof(tmp)) && recomp_diag_prepare_folder(tmp, out, n))
        return true;
    char *base = SDL_GetBasePath();
    if (base) {
        size_t len = strlen(base);
        while (len && (base[len - 1] == '/' || base[len - 1] == '\\')) base[--len] = 0;
        bool ok = snprintf(tmp, sizeof(tmp), "%s/diagnostics", base) < (int)sizeof(tmp) &&
                  recomp_diag_prepare_folder(tmp, out, n);
        SDL_free(base);
        if (ok) return true;
    }
    char *pref = SDL_GetPrefPath("NESRecomp", "diagnostics");
    if (pref) {
        bool ok = recomp_diag_prepare_folder(pref, out, n);
        SDL_free(pref);
        if (ok) return true;
    }
    return false;
}

static char s_config_path[1100];
void cyc_replay_set_config_path(const char *path) { snprintf(s_config_path, sizeof(s_config_path), "%s", path ? path : ""); }

static bool start_recorder(void);

bool cyc_replay_init(const char *title)
{
    const char *off = getenv("NESRECOMP_REPLAY_RECORD");
    if (off && *off == '0') {
        cyc_diagnostics_note("[replay] recording off (NESRECOMP_REPLAY_RECORD=0)");
        return false;
    }
    memset(&S, 0, sizeof(S));
    S.segment_frames = cyc_region() == CYC_REGION_PAL ? 500 : CYC_REPLAY_SEGMENT_FRAMES;
    S.limit = CYC_REPLAY_HISTORY_BYTES;
    const char *v = getenv("NESRECOMP_REPLAY_HISTORY_MIB");
    if (v && *v) {
        char *end;
        unsigned long mib = strtoul(v, &end, 10);
        if (!*end && mib >= 2 && mib <= 256) S.limit = (size_t)mib * 1024 * 1024;
    }
    v = getenv("NESRECOMP_REPLAY_SEGMENT_FRAMES");
    if (v && *v) {
        char *end;
        unsigned long n = strtoul(v, &end, 10);
        if (!*end && n >= 2 && n <= S.segment_frames) S.segment_frames = (unsigned)n;
    }
    size_t t = 0;
    for (const char *c = title ? title : "game"; *c && t + 1 < sizeof(S.title); ++c)
        S.title[t++] = ((*c >= '0' && *c <= '9') || (*c >= 'A' && *c <= 'Z') || (*c >= 'a' && *c <= 'z')) ? *c : '-';
    S.title[t] = 0;
    if (!t) strcpy(S.title, "game");
    S.enabled = true;
    if (!s_mod_allows) {
        /* Mods: Replay capture is off. Nothing is created (no folder, thread or file)
         * until the feature is turned on. */
        S.mod_paused = true;
        cyc_diagnostics_note("[replay] recording off (Mods: Replay capture is disabled; enable it in Mods to record)");
        return false;
    }
    return start_recorder();
}

/* The folder, the session (and its writer thread) and the stem: once, when recording first starts. */
static bool start_recorder(void)
{
    if (!choose_directory(S.dir, sizeof(S.dir))) {
        fprintf(stderr, "[replay] no writable diagnostics folder; replay recording is off\n");
        cyc_diagnostics_error("[replay] no writable diagnostics folder; replay recording is off\n");
        S.enabled = false;
        return false;
    }
    time_t now = time(NULL);
    struct tm *tm = localtime(&now);
    char stamp[32];
    if (!tm || !strftime(stamp, sizeof(stamp), "%Y%m%d-%H%M%S", tm)) strcpy(stamp, "session");
    snprintf(S.name, sizeof(S.name), "%s-replay-%s-%ld", S.title, stamp, replay_pid());
    if (!cyc_archive_begin(S.dir, S.name, sizeof S.name, S.recovery, sizeof S.recovery)) {
        cyc_diagnostics_error("[replay] cannot create the session recovery folder");
        S.enabled = false;
        return false;
    }
    snprintf(S.stem, sizeof(S.stem), "%s/%s", S.dir, S.name);
    RecompDiagSessionOptions o;
    recomp_diag_session_streaming_profile(&o, S.recovery, S.name);
    o.extension = ".cycreplay";
    o.segment_frames = S.segment_frames;
    o.history_segments = CYC_REPLAY_SEGMENTS;
    o.history_bytes = S.limit;
    o.queue_bytes = CYC_REPLAY_QUEUE_BYTES;
    S.ev = (char *)malloc(EV_CAP + 1);
    RecompDiagSession *session = recomp_diag_session_create(&o);
    if (!S.ev || !session || !recomp_diag_session_recording(session)) {
        const char *why = session ? recomp_diag_session_error(session) : "out of memory";
        cyc_diagnostics_error("[replay] could not start the replay session: %s", why ? why : "unknown error");
        free(S.ev); recomp_diag_session_destroy(session); S.ev = NULL; S.enabled = false;
        cyc_archive_finish(S.recovery, S.name, 0, 0, NULL);
        return false;
    }
    S.session = session;
    S.oldest_seen = 1;
    S.seen_loads = cyc_state_load_count;
    S.seen_hle = cyc_host_settings_revision;
    S.seen_mods = cyc_session_mods_revision;
    S.seen_policy = S.policy;
    cyc_cheat_change_hook = on_cheat;
    cyc_fds_change_hook = on_drive;
    S.started = true;
    char msg[1500];
    snprintf(msg, sizeof(msg), "[replay] recording to %s.zip (up to one hour or %u MiB of checkpoints, finalized on quit)", S.stem, (unsigned)(S.limit >> 20));
    printf("%s\n", msg);
    fflush(stdout);
    cyc_diagnostics_note("%s", msg);
    return true;
}

/* ---- segments ---- */

static void end_segment(void)
{
    if (S.recording) recomp_diag_session_end(S.session);
    S.recording = false;
}

static void zapper_line(char *out, size_t n, uint32_t frame, bool force)
{
    out[0] = 0;
    CycZapperState gun;
    cyc_zapper_state(&gun);
    if (!gun.port) return;
    int x = gun.x, y = gun.y, t = gun.trigger ? 1 : 0;
    if (!force && S.zapper_valid && x == S.zapx && y == S.zapy && t == S.zaptrig) return;
    S.zapper_valid = true;
    S.zapx = x; S.zapy = y; S.zaptrig = t;
    snprintf(out, n, "Z %u %d %d %d\n", frame, x, y, t);
}

static bool open_segment_impl(unsigned why, uint32_t frame);
static bool open_segment(unsigned why, uint32_t frame)
{
    uint64_t t = SDL_GetPerformanceCounter();
    bool ok = open_segment_impl(why, frame);
    t = SDL_GetPerformanceCounter() - t;
    S.t_open += t;
    ++S.opens;
    if (t > S.t_open_worst) S.t_open_worst = t;
    return ok;
}

static bool open_segment_impl(unsigned why, uint32_t frame)
{
    end_segment();
    if (segment_number()) ring_event(why == WHY_CAP ? CYC_REPLAY_EV_CLOSE : CYC_REPLAY_EV_DISCONT, segment_number(), frame);
    uint8_t *state = NULL;
    size_t len = 0;
    char err[200] = "";
    if (!cyc_state_save(&state, &len, err, sizeof(err))) {
        char msg[300];
        snprintf(msg, sizeof(msg), "cannot serialize the machine checkpoint: %s", err);
        stop_recording(msg);
        return false;
    }
    if (len + 8 + 1280 + 64 >= (size_t)CYC_REPLAY_QUEUE_BYTES / 2) {
        free(state);
        stop_recording("the machine checkpoint is larger than the bounded writer queue allows");
        return false;
    }
    const unsigned segment = recomp_diag_session_next_segment(S.session);
    char config[1280], mods[1280] = "";
    snprintf(config, sizeof(config), "%s", s_config_path[0] ? s_config_path : cyc_settings_default_path());
    if (cyc_session_mods_enabled()) {
        char *base = SDL_GetBasePath();
        if (base) { snprintf(mods, sizeof(mods), "%smods/state.toml", base); SDL_free(base); }
    }
    char *h = (char *)malloc(6144);
    if (!h) { free(state); stop_recording("out of memory"); return false; }
    size_t cap = 6144, at = 0;
#define H(...) do { int w_ = snprintf(h + at, cap - at, __VA_ARGS__); if (w_ > 0 && (size_t)w_ < cap - at) at += (size_t)w_; } while (0)
    const NesFdsHlePlan *plan = cyc_is_fds() ? cyc_host_hle_plan() : NULL;
    H("CYCREPLAY 2\nSEGMENT %u\nSESSION %s\nFIRST_FRAME %u\nWHY %s\n", segment, S.stem, frame,
      WHY_NAME[why < sizeof(WHY_NAME) / sizeof(WHY_NAME[0]) ? why : 0]);
    H("PROGRAM %s prg=%08X cart=%08X\n", cyc_native_program_name ? cyc_native_program_name : "", cyc_native_prg_hash,
      cyc_native_cart_hash);
    H("REGION %s\nFDS %d\nEXTRA_SCANLINES %u\nNATIVE %d\n", cyc_region() == CYC_REGION_PAL ? "pal" : "ntsc",
      cyc_is_fds() ? 1 : 0, cyc_extra_scanlines(), cyc_run_native ? 1 : 0);
    if (plan) H("HLE auto_swap=%d fast_load=%d\n", plan->auto_swap ? 1 : 0, plan->fast_load ? 1 : 0);
    H("POLICY %08X\nMODS %d\n", S.policy, cyc_session_mods_enabled() ? 1 : 0);
    int draw_w, draw_h;
    cyc_video_drawable_size(&draw_w, &draw_h);
    H("VIDEO %d %d %d %d\n", cyc_video_mode(), cyc_video_width(), draw_w, draw_h);
    const CycHostExtras *extras = cyc_session_extras();
    if (extras && extras->get_view_mode)
        H("VIEW_MODE %d\n", extras->get_view_mode(extras->ctx));
    char opts[2048];
    cyc_session_taken_options(opts, sizeof(opts));
    H("%s", opts);
    H("BEGIN\n");
#undef H
    /* copied beside the segment when present: <segment>.config.ini, <segment>.mods.toml */
    const RecompReplaySidecar copies[] = { { config, ".config.ini" }, { mods, ".mods.toml" } };
    bool ok = recomp_diag_session_begin(S.session, h, copies, 2, NULL, 0);
    free(h);
    if (ok) ok = recomp_diag_session_snapshot_raw(S.session, state, len);
    free(state);
    note_evictions();
    if (!ok || !check_writer()) {
        if (!S.failed) stop_recording("the replay session refused a write");
        return false;
    }
    if (!recomp_diag_session_segment_path(S.session, S.path, sizeof(S.path))) S.path[0] = 0;
    S.recording = true;
    S.seen_mode = cyc_video_mode(); S.seen_width = cyc_video_width();
    S.seen_draw_w = draw_w; S.seen_draw_h = draw_h;
    S.zapper_valid = false;
    S.first_row = true;
    S.seen_loads = cyc_state_load_count;
    S.seen_hle = cyc_host_settings_revision;
    S.seen_mods = cyc_session_mods_revision;
    S.seen_policy = S.policy;
    S.ev_len = 0;                        /* everything before the checkpoint is in it */
    S.ev_overflow = false;
    ring_event(CYC_REPLAY_EV_OPEN, segment, frame);
    return true;
}

void cyc_replay_suspend(const char *why)
{
    if (!S.enabled || S.failed || S.suspended) return;
    end_segment();
    S.suspended = true;
    char msg[200];
    snprintf(msg, sizeof(msg), "[replay] recording paused: %s (it resumes with a new segment afterwards)", why ? why : "unsupported mode");
    fprintf(stderr, "%s\n", msg);
    cyc_diagnostics_note("%s", msg);
    ring_event(CYC_REPLAY_EV_SUSPEND, segment_number(), cyc_ring_frame);
}

/* Mods turned Replay capture off: close the segment (the queue drains in order,
 * so every frame already recorded is whole), then record nothing until it is on again. */
static void pause_for_mods(void)
{
    if (S.mod_paused) return;
    S.mod_paused = true;
    if (!S.started) return;
    end_segment();
    char msg[200];
    snprintf(msg, sizeof(msg), "[replay] recording stopped (Mods: Replay capture disabled); segment %u closed", segment_number());
    fprintf(stderr, "%s\n", msg);
    cyc_diagnostics_note("%s", msg);
    ring_event(CYC_REPLAY_EV_SUSPEND, segment_number(), cyc_ring_frame);
}

static void frame_begin_impl(const uint8_t phys[2], const uint8_t logical[4], const uint8_t final_pads[2])
{
    S.pending_hash = false;
    if (!S.enabled || S.failed) return;
    if (!s_mod_allows) { pause_for_mods(); return; }
    if (!S.started && !start_recorder()) return;
    if (!check_writer()) return;
    unsigned why = 0;
    int draw_w, draw_h;
    cyc_video_drawable_size(&draw_w, &draw_h);
    uint32_t frame = cyc_ring_frame;
    if (S.mod_paused) {
        S.mod_paused = false;
        why = segment_number() ? WHY_RESUME : WHY_FIRST;     /* never recorded yet: the first segment is a start */
        const char *what = segment_number() ? "resumed" : "started";
        fprintf(stderr, "[replay] recording %s (Mods: Replay capture enabled)\n", what);
        cyc_diagnostics_note("[replay] recording %s (Mods: Replay capture enabled)", what);
    }
    if (S.suspended) { S.suspended = false; why = WHY_RESUME; }
    else if (why) { /* set above: Mods turned recording on */ }
    else if (!S.recording) why = WHY_FIRST;
    else if (recomp_diag_session_needs_segment(S.session, 0, 0)) why = WHY_CAP;   /* segment_frames rows */
    else if (S.seen_loads != cyc_state_load_count) why = WHY_LOAD;
    else if (S.seen_hle != cyc_host_settings_revision || S.seen_mods != cyc_session_mods_revision ||
             S.seen_policy != S.policy || S.seen_mode != cyc_video_mode() ||
             S.seen_width != cyc_video_width() || S.seen_draw_w != draw_w || S.seen_draw_h != draw_h) why = WHY_SETTINGS;
    else if (frame != S.next_frame || cyc_cycle_count() != S.last_cycles) why = WHY_SKIP;
    if (why && !open_segment(why, frame)) return;
    char buf[512];
    /* the frame's pre-actions, in the order they happened */
    if (S.ev_overflow) {
        /* too many to log: the checkpoint is the honest way to carry them */
        if (!open_segment(WHY_SETTINGS, frame)) return;
    }
    if (S.ev_len && !line(S.ev)) { check_writer(); return; }
    S.ev_len = 0;
    zapper_line(buf, sizeof(buf), frame, S.first_row);
    size_t n = strlen(buf);
    n += (size_t)snprintf(buf + n, sizeof(buf) - n, "E %u %08X %08X %08X %08X\n", frame,
        (unsigned)g_game_input[0], (unsigned)g_game_input[1], (unsigned)g_game_input[2], (unsigned)g_game_input[3]);
    n += (size_t)snprintf(buf + n, sizeof(buf) - n, "I %u %02X %02X %02X %02X %02X %02X %02X %02X\n", frame, phys[0], phys[1],
                          logical[0], logical[1], logical[2], logical[3], final_pads[0], final_pads[1]);
    if (!line(buf)) { check_writer(); return; }
    S.first_row = false;
    S.pending_hash = true;
    S.pending_frame = frame;
}

static void frame_end_impl(void)
{
    if (!S.pending_hash || S.failed || !S.recording) return;
    S.pending_hash = false;
    CycCpuState s;
    cyc_cpu_state(&s);
    char buf[200];
    int n = snprintf(buf, sizeof(buf), "H %u %016llX %016llX %04X %02X %02X %02X %02X %02X %llu\n", S.pending_frame,
                     (unsigned long long)cyc_mem_state_hash(), (unsigned long long)cyc_hw_state_hash(), s.pc, s.a, s.x, s.y,
                     s.s, s.p, (unsigned long long)cyc_cycle_count());
    if (n <= 0 || !line(buf)) { check_writer(); return; }
    recomp_diag_session_completed_frame(S.session);
    S.next_frame = S.pending_frame + 1;
    S.last_cycles = cyc_cycle_count();
}

void cyc_replay_frame_begin(const uint8_t phys[2], const uint8_t logical[4], const uint8_t final_pads[2])
{
    if (!S.enabled) return;
    uint64_t t = SDL_GetPerformanceCounter();
    frame_begin_impl(phys, logical, final_pads);
    S.t_begin += SDL_GetPerformanceCounter() - t;
}

void cyc_replay_frame_end(void)
{
    if (!S.enabled) return;
    uint64_t t = SDL_GetPerformanceCounter();
    bool recorded = S.pending_hash;
    frame_end_impl();
    S.t_end += SDL_GetPerformanceCounter() - t;
    if (recorded) ++S.frames;
}

bool cyc_replay_report(const uint32_t *pixels, unsigned width, unsigned height, const char *text,
                       char *out, size_t out_size)
{
    if (!S.started || !S.session || !recomp_diag_session_recording(S.session)) return false;
    uint8_t *state = NULL;
    size_t len = 0;
    char err[200] = "";
    if (!cyc_state_save(&state, &len, err, sizeof(err))) len = 0;
    bool ok = recomp_diag_session_report(S.session, state, len, pixels, width, height, text ? text : "", out, out_size);
    free(state);
    return ok;
}

void cyc_replay_shutdown(void)
{
    if (!S.started) return;
    S.started = false;
    cyc_cheat_change_hook = NULL;
    cyc_fds_change_hook = NULL;
    end_segment();
    RecompDiagSession *session = S.session;
    const unsigned segments = segment_number();
    const unsigned oldest = recomp_diag_session_oldest_segment(session);
    S.session = NULL;
    if (session) {
        const char *e = recomp_diag_session_destroy(session);
        double us = 1e6 / (double)SDL_GetPerformanceFrequency();
        char stats[512];
        snprintf(stats, sizeof(stats),
                 "[replay] %llu frames in %llu segments (last %u); recording cost per frame: %.1f us total (begin %.1f, hashes %.1f; "
                 "checkpoints are %.1f of begin); %llu checkpoints, mean %.2f ms, worst %.2f ms",
                 (unsigned long long)S.frames, (unsigned long long)S.opens, segments,
                 S.frames ? (double)(S.t_begin + S.t_end) * us / (double)S.frames : 0.0,
                 S.frames ? (double)S.t_begin * us / (double)S.frames : 0.0,
                 S.frames ? (double)S.t_end * us / (double)S.frames : 0.0,
                 S.frames ? (double)S.t_open * us / (double)S.frames : 0.0,
                 (unsigned long long)S.opens, S.opens ? (double)S.t_open * us / 1000.0 / (double)S.opens : 0.0,
                 (double)S.t_open_worst * us / 1000.0);
        printf("%s\n", stats);
        fflush(stdout);
        cyc_diagnostics_note("%s", stats);
        if (e && !S.failed) {
            fprintf(stderr, "[replay] %s; the last frames may be missing\n", e);
            cyc_diagnostics_error("[replay] %s; the last frames may be missing\n", e);
        }
        if (e || S.failed || !cyc_archive_finish(S.recovery, S.name, oldest, segments, cyc_diagnostics_log_path()))
            cyc_diagnostics_error("[replay] could not finalize ZIP. Recovery files in %s\n", S.recovery);
        else if (segments)
            cyc_diagnostics_note("[replay] saved %s.zip", S.stem);
    }
    free(S.ev);
    S.ev = NULL;
    S.recording = false;
    S.enabled = false;
}

#endif /* CYC_WITH_SDL */
