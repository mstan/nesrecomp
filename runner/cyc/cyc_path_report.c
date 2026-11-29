/* cyc_path_report.c - see cyc_path_report.h. */
#include "cyc_path_report.h"

#include "cpu6502.h"
#include "cyc_core.h"
#include "cyc_headroom.h"
#include "cyc_mod.h"
#include "cyc_run.h"
#include "hw_internal.h"

#include <stdarg.h>
#include <stdint.h>
#include <string.h>

/* Where each build-fixed selection came from (cyc.cmake / project.cmake):
 * NESRECOMP_PATH_<KEY>_IS_DEFAULT and the engine default as a bare token. */
#define PATH_STR_(x) #x
#define PATH_STR(x) PATH_STR_(x)
#define PATH_SOURCE(key) (NESRECOMP_PATH_##key##_IS_DEFAULT ? "engine default" \
    : "build option; engine default " PATH_STR(NESRECOMP_PATH_##key##_DEFAULT))
#ifndef NESRECOMP_PATH_PPU_IS_DEFAULT
#define NESRECOMP_PATH_PPU_IS_DEFAULT 0
#define NESRECOMP_PATH_PPU_DEFAULT not_recorded
#endif
#ifndef NESRECOMP_PATH_APU_IS_DEFAULT
#define NESRECOMP_PATH_APU_IS_DEFAULT 0
#define NESRECOMP_PATH_APU_DEFAULT not_recorded
#endif
#ifndef NESRECOMP_PATH_WAIT_IS_DEFAULT
#define NESRECOMP_PATH_WAIT_IS_DEFAULT 0
#define NESRECOMP_PATH_WAIT_DEFAULT not_recorded
#endif
#define NESRECOMP_PATH_SRC_PPU PATH_SOURCE(PPU)
#define NESRECOMP_PATH_SRC_APU PATH_SOURCE(APU)
#define NESRECOMP_PATH_SRC_WAIT PATH_SOURCE(WAIT)
#ifdef NESRECOMP_PATH_INTERVALS_FROM_BOARD
#define PATH_SRC_INTERVALS "title build board qualification"
#else
#define PATH_SRC_INTERVALS "engine default"
#endif

typedef struct { const char *name; CycPathReportLine fn; void *ctx; } Entry;
static Entry s_lines[32];
static unsigned s_line_count;

bool cyc_path_report_register(const char *name, CycPathReportLine fn, void *ctx)
{
    if (!name || !fn) return false;
    for (unsigned i = 0; i < s_line_count; ++i)
        if (!strcmp(s_lines[i].name, name)) { s_lines[i].fn = fn; s_lines[i].ctx = ctx; return true; }
    if (s_line_count >= sizeof s_lines / sizeof s_lines[0]) return false;
    s_lines[s_line_count++] = (Entry){ name, fn, ctx };
    return true;
}

static char s_fallback[16][160];
static unsigned s_fallback_count;

void cyc_path_report_fallback(const char *format, ...)
{
    char text[160];
    va_list args;
    va_start(args, format);
    vsnprintf(text, sizeof text, format, args);
    va_end(args);
    if (s_fallback_count < sizeof s_fallback / sizeof s_fallback[0])
        memcpy(s_fallback[s_fallback_count], text, sizeof text);
    ++s_fallback_count;
    printf("[path] fallback %s\n", text);
    fflush(stdout);
}

/* ---- text assembly ---- */

typedef struct { char *out; size_t size, used; } Sink;

static void put(Sink *s, const char *format, ...)
{
    if (!s->size || s->used + 1 >= s->size) return;
    va_list args;
    va_start(args, format);
    int n = vsnprintf(s->out + s->used, s->size - s->used, format, args);
    va_end(args);
    if (n > 0) s->used += (size_t)n < s->size - s->used ? (size_t)n : s->size - s->used - 1;
}

static double pct(uint64_t part, uint64_t whole) { return whole ? 100.0 * (double)part / (double)whole : 0.0; }

static void providers(Sink *s)
{
    const char *block = hw_native_interval_block_reason();
    CycNativeWaitStats wait;
    cyc_native_wait_stats(&wait);
    put(s, "[path] providers picture=%s (%s) audio=%s (%s) synthesis=%s clock=%s (%s) wait=%s (%s)\n",
        cyc_ppu_implementation(), NESRECOMP_PATH_SRC_PPU,
        cyc_apu_operation_available() ? "apu-operation" : "apu-cycle", NESRECOMP_PATH_SRC_APU,
        cyc_audio_synthesis() == CYC_AUDIO_SYNTH_BAND_LIMITED ? "band-limited" : "legacy",
        block ? "full-clock" : "native-intervals", block ? block : PATH_SRC_INTERVALS,
        !wait.built ? "cpu-loop" : wait.active ? "native-wait" : "cpu-loop",
        !wait.built ? NESRECOMP_PATH_SRC_WAIT : wait.active ? NESRECOMP_PATH_SRC_WAIT
                    : "built, deselected by the session profile");
}

static void image(Sink *s)
{
    put(s, "[path] image mapper=%u region=%s cpu=%s cartridge=%s%s%s cheats=%u\n",
        (unsigned)hw_cart.mapper, cyc_region() == CYC_REGION_PAL ? "pal" : "ntsc",
        cyc_run_native ? "recompiled+interpreter" : "interpreter-only",
        hw_prg_modified ? "code-overlay" : hw_prg_data_modified ? "data-overlay" : "stock",
        hw_prg_modified && hw_prg_data_modified ? "+data-overlay" : "",
        hw_extra_timing.extra_scanlines ? " extra-scanlines" : "",
        cyc_mod_rom_read_override_count());
}

static void cpu_split(Sink *s)
{
    uint64_t total = cyc_cycle_count();
    uint64_t interp = cyc_run_interp_rom_cycles + cyc_run_interp_ram_cycles +
                      cyc_run_interp_prg_ram_cycles + cyc_run_interp_other_cycles;
    put(s, "[path] cpu cycles=%llu recompiled=%.1f%% interpreted=%.1f%% (rom %.2f%% in %llu dispatch misses, "
           "ram %.2f%% in %llu instructions, $6000+ %.2f%%, $2000-$5FFF %.2f%%)\n",
        (unsigned long long)total, pct(cyc_run_native_cycles, total), pct(interp, total),
        pct(cyc_run_interp_rom_cycles, total), (unsigned long long)cyc_run_interp_rom_instructions,
        pct(cyc_run_interp_ram_cycles, total), (unsigned long long)cyc_run_interp_ram_instructions,
        pct(cyc_run_interp_prg_ram_cycles, total), pct(cyc_run_interp_other_cycles, total));
}

static void clock_split(Sink *s)
{
    uint64_t total = cyc_cycle_count();
#if NESRECOMP_HEADROOM_COUNTERS
    HrClockReason reasons[6];
    uint64_t full = 0, dma = 0;
    unsigned n = hr_clock_reasons(reasons, 6, &full, &dma);
    put(s, "[path] clock frames=%llu native_interval=%.1f%% full_clock=%.1f%% dma=%.1f%% full-clock reasons:",
        (unsigned long long)hr_frames, pct(hw_native_interval_cycles, total), pct(full, total), pct(dma, total));
    for (unsigned i = 0; i < n; ++i) put(s, " %s=%.1f%%", reasons[i].name, pct(reasons[i].cycles, total));
    put(s, n ? "\n" : " none\n");
#else
    put(s, "[path] clock native_interval=%.1f%% full_clock=%.1f%% (reasons: headroom counters not built)\n",
        pct(hw_native_interval_cycles, total), 100.0 - pct(hw_native_interval_cycles, total));
#endif
}

static void wait_split(Sink *s)
{
    CycNativeWaitStats wait;
    cyc_native_wait_stats(&wait);
    if (!wait.built) { put(s, "[path] wait native waits not built: idle loops run as CPU instructions\n"); return; }
    put(s, "[path] wait native=%.1f%% of cycles, %llu loop entries of %llu candidates (%llu declined)%s\n",
        pct(wait.cycles, cyc_cycle_count()), (unsigned long long)wait.entries, (unsigned long long)wait.attempts,
        (unsigned long long)(wait.attempts - wait.entries), wait.active ? "" : ", deselected");
}

static void fallbacks(Sink *s)
{
    if (!s_fallback_count) { put(s, "[path] fallbacks none\n"); return; }
    put(s, "[path] fallbacks %u\n", s_fallback_count);
    unsigned kept = s_fallback_count < 16 ? s_fallback_count : 16;
    for (unsigned i = 0; i < kept; ++i) put(s, "[path] fallback %s\n", s_fallback[i]);
}

size_t cyc_path_report_text(char *out, size_t size, bool at_exit)
{
    Sink s = { out, size, 0 };
    if (out && size) out[0] = 0;
    providers(&s);
    image(&s);
    if (at_exit) {
        cpu_split(&s);
        clock_split(&s);
        wait_split(&s);
    }
    fallbacks(&s);
    for (unsigned i = 0; i < s_line_count; ++i) {
        char line[512];
        line[0] = 0;
        if (s_lines[i].fn(s_lines[i].ctx, at_exit, line, sizeof line) && line[0])
            put(&s, "[path] %s %s\n", s_lines[i].name, line);
    }
    return s.used;
}

void cyc_path_report_print(FILE *out, const char *when)
{
    static char text[16384];
    static bool started;
    bool at_exit = when && !strcmp(when, "exit");
    /* A process that failed before its machine started has no paths. */
    if (at_exit && !started) return;
    started = true;
    cyc_path_report_text(text, sizeof text, at_exit);
    fprintf(out, "[path] report %s\n%s", when ? when : "", text);
    fflush(out);
}
