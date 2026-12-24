/* How long before the display's refresh a program's ticks begin, so that a picture is seen as soon after as it can be
 * and still comes in time.
 *
 * A program that makes one picture a refresh never empties the queue before the display again once it has filled, at the
 * start or after a late picture, and every picture then waits its turn: a movement of the mouse is seen four refreshes
 * later instead of three. So the start of the ticks slides, too slowly to be seen, to where the slowest picture of
 * the last seconds is ready just before the display takes it. No picture is left out for that. When one comes too late
 * all the same, the queue has grown by a refresh by itself, and the sliding begins anew from there.
 *
 * How early the display wants a picture nobody tells: it is learnt from those it did not take in time.
 *
 * Pure arithmetic: times in seconds, by any one clock. Not safe to use from two threads at once. */
#ifndef CB_QUEUE_H
#define CB_QUEUE_H
#include <math.h>
#include <string.h>

enum { QUEUE_PARTS = 10 };              /* of the time looked back on */
typedef struct {
    double begun, shown;                /* of the last picture */
    double need;                        /* how long before a refresh a picture must be ready to be shown at it, as learnt */
    double most[QUEUE_PARTS];           /* the longest any picture took from its tick to being ready, in each part */
    int part, sliding;
    double full;                        /* from the tick to the display at first, when nothing had slid: the queue is no longer than that */
    double part_at, since;              /* when this part began; since when there was a picture each refresh (0: there is not) */
    unsigned late;
} Queue;

#define QUEUE_LOOKS 10.0                /* seconds looked back on */
#define QUEUE_STEADY 1.0                /* so long a picture each refresh, before anything slides */
#define QUEUE_SPARE 0.0015              /* on top of what is known to be needed */
#define QUEUE_SLIDES 0.006              /* of a second: a refresh in a second and a half */

/* The window has another size: what it is shown by may be another way too, and take pictures later. */
static void queue_anew(Queue *q) { memset(q, 0, sizeof *q); q->need = 0.001; }

/* A picture was shown, or never was (shown 0). Returns how much later each refresh's ticks should begin than the last
 * one's did, until the next word: less than 0 for sooner. *steady: whether there is a picture each refresh at all. */
static double queue_shown(Queue *q, double period, double begun, double ready, double shown, int *steady) {
    *steady = 0;
    if (shown <= 0 || period <= 0) { q->shown = q->since = 0; return 0; }  /* a window nobody sees */
    double last = q->shown, before = q->begun, took = ready - begun;
    q->shown = shown;
    q->begun = begun;
    if (last <= 0 || shown <= last || shown - last > 12 * period || !q->since) {
        q->since = q->part_at = shown;
        q->part = q->sliding = 0;
        q->full = 0;
        memset(q->most, 0, sizeof q->most);
        return 0;
    }
    if (shown - q->part_at >= QUEUE_LOOKS / QUEUE_PARTS) {
        q->part = (q->part + 1) % QUEUE_PARTS;
        q->most[q->part] = 0;
        q->part_at = shown;
    }
    if (took > q->most[q->part]) q->most[q->part] = took;
    /* late: the refresh after the last one's was its own, unless the program itself left one out */
    if (shown - last > 1.5 * period && begun - before < 1.5 * period) {
        double early = last + period - ready;           /* it was ready so long before, and yet not taken */
        if (early > 0) q->need = fmax(q->need, fmin(early + 0.0002, 2.6 * period));
        q->late++;
    }
    if (shown - q->since < QUEUE_STEADY) return 0;
    if (!q->full) q->full = shown - begun;
    *steady = 1;
    double longest = 0;
    for (int i = 0; i < QUEUE_PARTS; i++) longest = fmax(longest, q->most[i]);
    double off = shown - begun - fmin(q->need + QUEUE_SPARE + longest, q->full);
    if (fabs(off) > 0.0005) q->sliding = 1;
    if (fabs(off) < 0.0001) q->sliding = 0;
    if (!q->sliding) return 0;
    double step = QUEUE_SLIDES * period;
    return off > step ? step : off < -step ? -step : off * 0.2;
}
#endif
