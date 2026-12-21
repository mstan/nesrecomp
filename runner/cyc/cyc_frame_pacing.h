/* Presentation debt never changes the number or timing of guest frames.
 * Skip a picture while catching up after a blocking present on a slower
 * display. Still refresh at least every six guest periods on an overloaded
 * host, so a machine that cannot catch up does not leave a frozen picture. */
#pragma once
#include <stdbool.h>
#include <stdint.h>

/* Display lock: how many refreshes (1..6) one machine frame spans when the
 * display refreshes a whole number of times per frame, within 0.5% (the
 * audio bridge's rate-control range); else 0. *period is then n / refresh_hz
 * seconds, the frame period VSync gives the machine. */
static inline int cyc_frame_lock_refreshes(double frame_seconds, int refresh_hz, double *period)
{
    if (refresh_hz <= 0 || frame_seconds <= 0) return 0;
    const int n = (int)(frame_seconds * refresh_hz + 0.5);
    if (n < 1 || n > 6) return 0;
    const double p = (double)n / refresh_hz;
    if (p < frame_seconds * 0.995 || p > frame_seconds * 1.005) return 0;
    *period = p;
    return n;
}

static inline bool cyc_frame_present_due(uint64_t now, uint64_t next,
                                        uint64_t period, uint64_t shown,
                                        bool synced, bool unpaced)
{
    return unpaced || !synced || now < next || now - next < period ||
           now - shown >= 6 * period;
}
