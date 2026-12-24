/* How long before the display's refresh a program's ticks begin, so that a picture is seen as soon after as it can be
 * and still comes in time.
 *
 * A program that makes one picture a refresh never empties the queue before the display again once it has filled, at the
 * start or after a late picture, and every picture then waits its turn: a movement of the mouse is seen four refreshes
 * later instead of three. So while its pictures take about the same time, the start of the ticks slides, too slowly to
 * be seen, to where the slowest of them is ready just before the display takes it. No picture is left out for that. A
 * full queue is what hides a slow picture, though: when one comes too late the ticks go back to where they were at
 * once, and stay there for longer each time it happens.
 *
 * Nobody tells how early the display wants a picture. A window's goes to the window manager first, which takes what is
 * ready at one refresh and has it on the display two later: that is taken to be so until pictures show that it is not.
 *
 * Pure arithmetic: times in seconds, by any one clock. Not safe to use from two threads at once. */
#ifndef CB_QUEUE_H
#define CB_QUEUE_H
#include <math.h>
#include <string.h>

#ifndef QUEUE_LOOKS
#define QUEUE_LOOKS 30.0                /* seconds looked back on */
#define QUEUE_SPARE 0.001               /* for a picture slower than any in that time */
#endif
#define QUEUE_WAITS 10.0                /* seconds after a late picture, twice as long after each */
#define QUEUE_WAITS_MOST 640.0
#define QUEUE_TAKES 0.0004              /* a picture must be ready so long before the refresh it is taken at */
#define QUEUE_SLIDES 0.006              /* of a second: a refresh in a second and a half */
/* the words for: back to where the ticks were at first, and the same when the display repeated so many pictures, which
 * has made the queue as much longer by itself (QUEUE_HOME - 1 for one of them) */
#define QUEUE_HOME -1.0

enum { QUEUE_PARTS = 20 };              /* of the time looked back on */
typedef struct {
    double begun, shown;                /* of the last picture */
    double period, need;                /* how long before a refresh a picture must be ready to be shown at it */
    double most[QUEUE_PARTS];           /* the longest any picture took from its tick to being ready, in each part */
    int part, sliding, away, sooner;    /* away: the ticks begin later than at first; sooner: pictures that were shown sooner after they were ready than `need` */
    double part_at, since;              /* when this part began; since when there was a picture each refresh (0: there is not) */
    double waits, not_before, calm;     /* after the next late picture; nothing slides before; since when none was late */
    unsigned late;
} Queue;

/* The window has another size: what it is shown by may be another way too, and take pictures later. */
static inline void queue_anew(Queue *q) { memset(q, 0, sizeof *q); }

/* A picture was shown, or never was (shown 0). Returns how much later each refresh's ticks should begin than the last
 * one's did, until the next word, or QUEUE_HOME. *steady: whether there is a
 * picture each refresh at all. */
static inline double queue_shown(Queue *q, double period, double begun, double ready, double shown, int *steady) {
    *steady = 0;
    if (shown <= 0 || period <= 0) { q->shown = q->since = 0; return 0; }  /* a window nobody sees */
    if (fabs(period - q->period) > 0.02 * period) {                        /* another display */
        q->period = period;
        q->need = 2 * period + QUEUE_TAKES;
        q->sooner = 0;
    }
    double last = q->shown, before = q->begun, took = ready - begun;
    q->shown = shown;
    q->begun = begun;
    if (last <= 0 || shown <= last || shown - last > 12 * period || !q->since) {
        q->since = q->part_at = shown;
        q->part = q->sliding = q->away = 0;
        memset(q->most, 0, sizeof q->most);
        return 0;
    }
    if (shown - q->part_at >= QUEUE_LOOKS / QUEUE_PARTS) {
        q->part = (q->part + 1) % QUEUE_PARTS;
        q->most[q->part] = 0;
        q->part_at = shown;
    }
    if (took > q->most[q->part]) q->most[q->part] = took;
    if (!q->waits) q->waits = QUEUE_WAITS;
    /* late: the refresh after the last one's was its own, unless the program itself left one out */
    if (shown - last > 1.5 * period && begun - before < 1.5 * period) {
        double early = last + period - ready;           /* it was ready so long before, and yet not taken */
        if (early > 0) q->need = fmax(q->need, fmin(early + 0.0002, 2.6 * period));
        q->late++;
        q->sliding = 0;
        q->calm = shown;
        if (!q->away) return 0;                         /* the full queue did not hide it either */
        q->away = 0;
        q->not_before = shown + q->waits;
        q->waits = fmin(q->waits * 2, QUEUE_WAITS_MOST);
        *steady = 1;
        return QUEUE_HOME - floor((shown - last) / period - 0.5);
    }
    /* shown a good deal sooner than a window's picture can be: it goes to the display by itself */
    if (shown - ready < q->need - 0.002 && q->need > 2 * period && ++q->sooner >= 3) q->need = period + QUEUE_TAKES;
    if (shown - q->calm > 2 * q->waits + 60) { q->waits = fmax(q->waits / 2, QUEUE_WAITS); q->calm = shown; }
    if (shown - q->since < QUEUE_LOOKS || shown < q->not_before) return 0;
    *steady = 1;
    double longest = 0;
    for (int i = 0; i < QUEUE_PARTS; i++) longest = fmax(longest, q->most[i]);
    double off = shown - begun - (q->need + QUEUE_SPARE + longest), step = QUEUE_SLIDES * period;
    if (off < -0.0003 && q->away) {     /* one came close to being late: back before the next one is */
        q->away = q->sliding = 0;
        return QUEUE_HOME;
    }
    if (off > 0.0005) q->sliding = 1;
    if (off < 0.0001) q->sliding = 0;
    if (!q->sliding) return 0;
    q->away = 1;
    return off > step ? step : off * 0.2;
}
#endif
