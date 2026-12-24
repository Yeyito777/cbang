/* When ticks begin before the display's refresh (src/queue.h), against a display that is only arithmetic: a refresh every
 * 1/120 s, one picture at each and none before it has been ready `need` ahead of it, and so many pictures on their way
 * at most; the next waits until one of them is on the display. */
#include <stdio.h>
#include <stdlib.h>
#include "../src/queue.h"

#define P (1 / 120.0)
enum { MOST = 40000 };
typedef struct {
    const char *name;
    double gpu, jitter, slow_every, slow;       /* a picture's time on the GPU; now and then one takes so much longer */
    double need; int way;                       /* what the display wants; how many are on their way at most */
    double most_ms; int most_repeats;           /* what half the pictures of the last two of four minutes may take; how many more may be repeated than with nothing sliding */
} Case;
typedef struct { double p50; int repeats, left; double fastest; } Result;

static double gauss(void) { double s = 0; for (int i = 0; i < 12; i++) s += rand() / (RAND_MAX + 1.0); return s - 6; }
static int by_size(const void *a, const void *b) { double x = *(double *)a, y = *(double *)b; return x < y ? -1 : x > y; }

static double begun[MOST], took[MOST], shown[MOST], waited[MOST];
static int picture[MOST];
static int made;
static double slid, start;      /* how much later than at first the ticks begin (src/floor.c's tell_main); when the next would without it */
static int home;

static void tick(double later) {
    if (home) { slid = slid > 0.001 ? slid - 0.001 : 0; home = slid > 0; }
    else if (later > 0) slid += later;
    begun[made++] = start + slid;
    start += P;
}

static void go_home(double word) {
    for (int n = (int)(QUEUE_HOME - word + 0.5); n > 0 && slid >= P; n--) { slid -= P; start += P; }     /* the queue is longer by itself */
    home = 1;
}

static Result run(const Case *c, int on, int n) {
    Queue q;
    queue_anew(&q);
    Result r = { 0 };
    srand(7);
    double next = c->slow_every;
    for (int i = 0; i < n; i++) {
        took[i] = 0.0015 + c->gpu + c->jitter * gauss();
        if (c->slow_every && i * P >= next) { took[i] += c->slow; next += c->slow_every; }
    }
    double later = 0, free_at = 0;
    int m = 0, told = 0, last = -1;
    made = home = 0;
    slid = start = 0;
    tick(0);
    while (last + 1 < n - 1) {
        double t = free_at;
        while (made < n && begun[made - 1] + 0.0015 < t) tick(on ? later : 0);
        if (last + 1 >= made) tick(on ? later : 0);
        t = fmax(t, begun[last + 1] + 0.0015);
        if (m >= c->way) t = fmax(t, shown[m - c->way] - 0.0015);       /* one of those on their way, a little before it is seen */
        for (; told < m && shown[told] <= t; told++) {
            int steady, k = picture[told];
            later = queue_shown(&q, P, begun[k], begun[k] + took[k], shown[told], &steady);
            if (later > r.fastest) r.fastest = later;
            if (on && later <= QUEUE_HOME) go_home(later);
        }
        while (made < n && begun[made - 1] + 0.0015 <= t) tick(on ? later : 0);
        int i = made - 1;
        while (i > last + 1 && begun[i] + 0.0015 > t) i--;      /* the newest there is by now */
        r.left += i - last - 1;
        double ready = fmax(begun[i] + took[i], t + 0.0003), at = ceil((ready + c->need - 0.0025) / P) * P + 0.0025;
        if (!m) at += 2 * P;                                    /* the queue is full from the start */
        if (m && at < shown[m - 1] + P * 0.5) at = shown[m - 1] + P;
        if (m) { int gap = (int)((at - shown[m - 1]) / P + 0.5); if (gap > 1) r.repeats += gap - 1; }
        picture[m] = i;
        shown[m] = at;
        waited[m++] = at - begun[i];
        last = i;
        free_at = t + 0.0003;
    }
    qsort(waited + m / 2, (size_t)(m - m / 2), sizeof *waited, by_size);
    r.p50 = waited[m / 2 + (m - m / 2) / 2] * 1000;
    return r;
}

/* A program that sleeps between its ticks, and makes a picture of each piece of news: one every `every`, faster than the
 * display takes them. Returns how old, in ms, what a picture shows is when it is seen, for half of them. */
static double flood(double p, double every, double gpu, double jitter, double slow_every, double slow, double need, int on, int *repeats, int *late) {
    enum { N = 6000 };
    static double ready[N], seen[N], age[N];
    Line l = { 0 };
    int told = 0;
    double news = 0, t = 0, next = slow_every;
    srand(11);
    *repeats = *late = 0;
    for (int m = 0; m < N; m++) {
        double from = t;
        if (news + every > t) t = news += every;                        /* nothing new yet */
        for (; told < m && seen[told] + 0.0003 <= t; told++) line_shown(&l, (unsigned)told, ready[told], seen[told]);
        double wait = on ? line_wait(&l, t) : 0;
        if (wait > 0) t += wait + 0.0003 * rand() / RAND_MAX;
        if (m >= 3) t = fmax(t, seen[m - 3] - 0.0015);                  /* so many are on their way at most */
        while (news + every <= t) news += every;                        /* what is newest goes */
        ready[m] = t + gpu + jitter * fabs(gauss());
        if (slow_every && t > next) { ready[m] += slow; next += slow_every; ++*late; }
        seen[m] = ceil((ready[m] + need - 0.0025) / p) * p + 0.0025;
        if (m && seen[m] < seen[m - 1] + p * 0.5) seen[m] = seen[m - 1] + p;
        if (m) *repeats += (int)((seen[m] - seen[m - 1]) / p + 0.5) - 1;
        age[m] = seen[m] - news;
        line_sent(&l, p, t);
        t = fmax(t + 0.0003, from);
    }
    qsort(age, N, sizeof *age, by_size);
    return age[N / 2] * 1000;
}

int main(void) {
    static const Case all[] = {
        { "light, a window",                     0.0010, 0.0001, 0,   0,     0.0169, 3, 23.0, 0 },
        { "6.5 ms, a window",                    0.0065, 0.0001, 0,   0,     0.0169, 3, 27.5, 0 },
        { "6.5 ms, uneven",                      0.0065, 0.0004, 0,   0,     0.0169, 3, 29.5, 0 },
        { "one 3 ms slower every 7 s",           0.0065, 0.0002, 7,   0.003, 0.0169, 3, 31.0, 0 },
        { "one 7 ms slower every 4 s",           0.0065, 0.0002, 4,   0.007, 0.0169, 3, 35.9, 0 },
        { "one 7 ms slower every 0.7 s",         0.0065, 0.0002, 0.7, 0.007, 0.0169, 3, 35.9, 0 },
        { "one 7 ms slower every 50 s",          0.0065, 0.0002, 50,  0.007, 0.0169, 3, 35.9, 4 },
        { "one 30 ms slower every 15 s",         0.0065, 0.0002, 15,  0.030, 0.0169, 3, 35.9, 0 },
        { "one 30 ms slower every 50 s",         0.0065, 0.0002, 50,  0.030, 0.0169, 3, 35.9, 4 },
        { "a window that wants them earlier",    0.0065, 0.0002, 0,   0,     0.0190, 3, 35.9, 2 },
        { "6.5 ms, straight to the display",     0.0065, 0.0001, 0,   0,     0.0086, 2, 27.6, 0 },
    };
    int bad = 0;
    for (size_t i = 0; i < sizeof all / sizeof all[0]; i++) {
        Result a = run(&all[i], 0, 28800), b = run(&all[i], 1, 28800);
        printf("%-34s nothing slides: %5.1f ms, %2d repeated, %2d left out | sliding: %5.1f ms, %2d repeated, %2d left out\n", all[i].name, a.p50, a.repeats, a.left, b.p50, b.repeats, b.left);
        if (b.p50 > all[i].most_ms || b.p50 > a.p50 + 0.2 || b.repeats > a.repeats + all[i].most_repeats || b.left > a.left + all[i].most_repeats) { printf("    too much: at most %.1f ms and %d more repeated or left out\n", all[i].most_ms, all[i].most_repeats); bad = 1; }
        if (b.fastest > QUEUE_SLIDES * P + 1e-9) { printf("    a tick slid by %.3f ms at once\n", b.fastest * 1000); bad = 1; }
    }
    /* a window nobody sees, and a program that does not make a picture each refresh */
    Queue q;
    int steady = 1;
    queue_anew(&q);
    for (int i = 0; i < 1000; i++) if (queue_shown(&q, P, i * P, i * P + 0.005, 0, &steady) || steady) bad = 1;
    for (int i = 0; i < 1000; i++) if (queue_shown(&q, 0, i * P, i * P + 0.005, i * P + 0.03, &steady) || steady) bad = 1;
    for (int i = 0; i < 400; i++) if (queue_shown(&q, P, i * 0.2, i * 0.2 + 0.005, i * 0.2 + 0.03, &steady) || steady) bad = 1;
    static const struct { const char *name; double p, every, gpu, jitter, slow_every, slow, need, most_ms; } floods[] = {
        { "a flood at 120 Hz",                  1 / 120.0, 0.0040, 0.0007, 0.0002, 0,   0,      0.0169, 24.2 },
        { "a flood at 60 Hz",                   1 / 60.0,  0.0040, 0.0007, 0.0002, 0,   0,      0.0336, 40.8 },
        { "a flood at 165 Hz",                  1 / 165.0, 0.0040, 0.0007, 0.0002, 0,   0,      0.0124, 19.6 },
        { "news just faster than the display",  1 / 120.0, 0.0080, 0.0007, 0.0002, 0,   0,      0.0169, 26.0 },
        { "a flood, 5 ms on the GPU",           1 / 120.0, 0.0040, 0.0050, 0.0003, 0,   0,      0.0169, 27.6 },
        { "a flood, one 9 ms late every 1 s",   1 / 120.0, 0.0040, 0.0007, 0.0002, 1,   0.009,  0.0169, 25.0 },
        { "a flood, one 20 ms late every 2 s",  1 / 120.0, 0.0040, 0.0007, 0.0002, 2,   0.020,  0.0169, 25.0 },
        { "a display that wants them earlier",  1 / 120.0, 0.0040, 0.0007, 0.0002, 0,   0,      0.0205, 25.0 },
        { "straight to the display",            1 / 120.0, 0.0040, 0.0007, 0.0002, 0,   0,      0.0086, 24.2 },
    };
    for (size_t i = 0; i < sizeof floods / sizeof floods[0]; i++) {
        int r0, r1, late;
        double a = flood(floods[i].p, floods[i].every, floods[i].gpu, floods[i].jitter, floods[i].slow_every, floods[i].slow, floods[i].need, 0, &r0, &late);
        double b = flood(floods[i].p, floods[i].every, floods[i].gpu, floods[i].jitter, floods[i].slow_every, floods[i].slow, floods[i].need, 1, &r1, &late);
        int most = late * (int)ceil(floods[i].slow / floods[i].p) + 15;
        printf("%-36s as they come: %5.1f ms old, %3d repeated | one a refresh: %5.1f ms old, %3d repeated (%d late)\n", floods[i].name, a, r0, b, r1, late);
        if (b > floods[i].most_ms || b > a + 0.2 || r1 > most) { printf("    too much: at most %.1f ms and %d repeated\n", floods[i].most_ms, most); bad = 1; }
    }
    if (bad) printf("the start of the ticks is not where it should be\n");
    return bad;
}
