/*
 * cyc_path_report.h - which execution paths this exe resolved to, and how
 * much of the run each one carried. Printed at startup (after netplay settles
 * its profile, before frame 0) and at exit, on stdout, in every build: the
 * windowed player's session log captures stdout (cyc_diagnostics.c), so an
 * absent fast path is visible in the log a player sends. Every line starts
 * with "[path] ".
 *
 * Cost: nothing per frame. Lines are formatted only when the report prints,
 * from counters the machine keeps anyway (cyc_run.h, hw.h, the always-on
 * headroom counters in cyc_headroom.h).
 *
 * Other subsystems add their own line here - this is the one place:
 *
 *   static bool my_line(void *ctx, bool at_exit, char *out, size_t size) {
 *       snprintf(out, size, "picture provider=%s spans=%llu", ...);
 *       return true;                        // false: no line this time
 *   }
 *   cyc_path_report_register("picture", my_line, NULL);
 *
 * Registration may happen any time before the report prints (a constructor,
 * power-on, a provider's init). A second registration under the same name
 * replaces the first. The report prints "[path] <name> <text>".
 */
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdio.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef bool (*CycPathReportLine)(void *ctx, bool at_exit, char *out, size_t size);

/* false only when the table (32 entries) is full or name/fn is NULL. */
bool cyc_path_report_register(const char *name, CycPathReportLine fn, void *ctx);

/* A visible fallback the run took (an alternate image on the interpreter, a
 * provider that declined at startup, ...): counted, kept (first 16 texts),
 * echoed once to stdout as "[path] fallback <text>" and repeated in the exit
 * report. printf-style. */
void cyc_path_report_fallback(const char *format, ...);

/* Print the whole report: when = "startup" or "exit". */
void cyc_path_report_print(FILE *out, const char *when);

/* The same text into a buffer; returns bytes written (truncated to size-1). */
size_t cyc_path_report_text(char *out, size_t size, bool at_exit);

#ifdef __cplusplus
}
#endif
