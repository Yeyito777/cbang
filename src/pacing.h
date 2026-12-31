/* Ticks due on one pass of the holder. All times in ms. */
#ifndef CB_PACING_H
#define CB_PACING_H
#include <math.h>

typedef struct {
    double acc;                         /* time left after whole ticks */
    double display, span, error, previous, correction, balance;
    int tracking;
} CbPacing;

/* A live window rate uses the display signal up to the refresh rate and
 * the timer above it. Use the nominal period for tick accounting, so that
 * e.g. a 59.94 Hz display gets one 60 Hz tick on every refresh. */
static inline int pace_window(int request, int fallback, int mode, double *display) {
    int hz = *display > 0 ? (int)round(1000.0 / *display) : mode;
    if (hz < 10 || hz > 1000) hz = 0;
    int rate = request ? request : hz ? hz : fallback;
    if (*display > 0) *display = hz && rate <= hz ? 1000.0 / hz : 0;
    return rate;
}

static inline double pace_elapsed(CbPacing *p, double elapsed, double tick, double display, int refreshes) {
    double grid = refreshes && display ? fmin(tick, display) : tick;
    double k = floor(elapsed / grid + 0.5);
    double dt = elapsed;
    /* A late start after a long tick still belongs to its refresh, as does the short pass after it. */
    if (refreshes && fabs(elapsed - refreshes * display) < 1.5 * display) dt = refreshes * display;
    else if (k >= 1 && fabs(elapsed - k * grid) < 0.25 * grid) dt = k * grid;
    if (p->display != display || dt > 250.0) *p = (CbPacing){ .acc = p->acc, .display = display };
    if (dt > 250.0) return tick;   /* after a long stall, carry on from here */
    if (!display) return dt;

    /* Some compositors report the maximum rate even when refreshes come more slowly.
     * Require two windows off by over 2.5% in the same direction. A single late
     * pass and a 59.94 Hz display reported as 60 keep exactly the same ticks. */
    double error = elapsed - dt;
    p->span += elapsed;
    p->error += error;
    p->correction += (error - p->correction) / 8;
    if (p->tracking) p->balance += error;
    if (p->span >= 160) {
        double off = fabs(p->error) > .025 * p->span ? p->error : 0;
        if (!p->tracking && off * p->previous > 0) {
            p->tracking = 1;
            p->balance = off + p->previous;
        } else if (!off && !p->previous && fabs(p->balance) < tick) {
            p->tracking = 0;
        }
        p->previous = off;
        p->span = p->error = 0;
    }
    if (p->tracking) {
        /* Smooth the measured difference. Pay back time lost while detecting
         * the change at no more than a quarter tick extra per pass. */
        double pay = fmax(-tick / 4, fmin(tick / 4, p->balance / 16));
        double adjust = fmax(-dt, p->correction + pay);
        p->balance -= adjust;
        dt += adjust;
    }
    return dt;
}

static inline int pace_due(CbPacing *p, double elapsed, double tick, double display, int refreshes,
                           int paused, int woken) {
    if (paused || woken || tick <= 0) {
        /* Pausing keeps a partial tick. After sleeping, time starts over with one tick. */
        *p = (CbPacing){ .acc = paused ? p->acc : 0 };
        return !paused;
    }
    double dt = pace_elapsed(p, elapsed, tick, display, refreshes);
    p->acc += dt;
    int due = (int)floor(p->acc / tick + 1e-6);
    if (due > 8) { p->acc = 0; return 8; }
    p->acc -= due * tick;
    return due;
}
#endif
