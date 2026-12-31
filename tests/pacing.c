/* A synthetic display drives the same elapsed-time calculation as the holder. */
#include "../src/pacing.h"
#include <stdio.h>
#include <stdlib.h>

static int original_due(double *acc, double tick, double dt) {
    *acc += dt;
    int n = (int)floor(*acc / tick + 1e-6);
    if (n > 8) { *acc = 0; return 8; }
    *acc -= n * tick;
    return n;
}

enum { FIXED, JITTER, MISSED, STALL, VARIABLE, RESUME, RECOVER };

static int test(const char *name, int advertised, double actual, int rate, int mode, int limit) {
    double display = floor(1e6 / advertised) / 1000, tick = 1000.0 / rate;
    double original = 0, wall = 0;
    CbPacing pace = {0};
    int total = 0, peak = 0, mismatches = 0;
    for (int i = 0; i < advertised * 12; i++) {
        int n = mode == MISSED && i == 300 ? 2 : 1;
        double hz = actual;
        if (mode == VARIABLE) hz = 117.5 + 47.5 * sin(i * .033);
        if (mode == RECOVER && i >= advertised * 4) hz = advertised;
        if (mode == RESUME && i == advertised * 4) {
            double saved = pace.acc;
            if (pace_due(&pace, 5000, tick, display, 1, 1, 0) || pace.acc != saved || pace.tracking) return 1;
        }
        double elapsed = n * 1000.0 / hz;
        if (mode == JITTER) {
            elapsed += i % 2 ? -0.8 : 0.8;
            if (i == 300) elapsed += display * .8;
            if (i == 301) elapsed -= display * .8;
        }
        if (mode == STALL && i == 300) elapsed = 100;
        wall += elapsed;
        int ticks = pace_due(&pace, elapsed, tick, display, n, 0, 0);
        if (ticks > peak) peak = ticks;
        total += ticks;
        if (mode <= MISSED || mode == STALL) {
            double legacy = mode == STALL && i == 300 ? elapsed : n * display;
            if (ticks != original_due(&original, tick, legacy)) mismatches++;
        }
    }
    double error = total * tick + pace.acc - wall;
    printf("%s: error %.3f ms, up to %d ticks, %d changed frames\n", name, error, peak, mismatches);
    return fabs(error) > 20 || peak > limit || mismatches ||
           ((mode <= STALL || mode == RECOVER) && pace.tracking);
}

int main(void) {
    int failed = 0;
    double d = 16.683;
    if (pace_window(0, 120, 0, &d) != 60 || d != 1000.0 / 60) failed++;
    d = 6.944;
    if (pace_window(0, 120, 60, &d) != 144 || d != 1000.0 / 144) failed++;
    if (pace_window(73, 120, 60, &d) != 73 || !d) failed++;
    if (pace_window(240, 120, 60, &d) != 240 || d) failed++;
    if (pace_window(0, 120, 165, &d) != 165 || d) failed++;
    if (pace_window(0, 120, 0, &d) != 120 || d) failed++;
    failed += test("60", 60, 60, 120, FIXED, 2);
    failed += test("120", 120, 120, 120, FIXED, 2);
    failed += test("144", 144, 144, 144, FIXED, 1);
    failed += test("59.94", 60, 59.94, 120, FIXED, 2);
    failed += test("jitter", 120, 120, 120, JITTER, 2);
    failed += test("missed refresh", 60, 60, 120, MISSED, 4);
    failed += test("100 ms stall", 60, 60, 60, STALL, 6);
    failed += test("144 reported, 158 actual", 144, 158, 144, RESUME, 2);
    failed += test("165 reported, 100 actual", 165, 100, 165, RESUME, 2);
    failed += test("70 to 165", 165, 165, 120, VARIABLE, 3);
    failed += test("back to 120", 120, 90, 120, RECOVER, 2);
    return failed ? EXIT_FAILURE : EXIT_SUCCESS;
}
