/* Additions to rt.h for MinGW, also used by the compiler itself. */
#ifndef CBANG_RT_WIN_H
#define CBANG_RT_WIN_H
#if !defined(_WIN64) || !defined(__x86_64__)
#error "C! on Windows needs an x86_64 Windows compiler"
#endif
#include <stdint.h>
#include <stddef.h>
#include <string.h>

/* The Windows CRT lacks memmem. Use the two-way string search: linear time
 * even for a slice full of one byte, and no scratch space to allocate.
 * Find the maximal suffix in each of the two orders on bytes. */
static inline size_t cb_suffix(const uint8_t *s, size_t n, int reverse, size_t *period) {
    size_t best = 0, next = 1, same = 0, step = 1;
    while (next + same < n) {
        int d = s[next + same] - s[best + same];
        if (!d) {
            if (++same == step) { next += step; same = 0; }
        } else if (reverse ? d > 0 : d < 0) {
            next += same + 1;
            step = next - best;
            same = 0;
        } else {
            best = next++;
            same = 0;
            step = 1;
        }
    }
    *period = step;
    return best;
}

static inline void *memmem(const void *data, size_t len, const void *text, size_t n) {
    const uint8_t *s = data, *t = text;
    if (!n) return (void *)s;
    if (n > len) return NULL;
    if (n == 1) return memchr(s, *t, len);
    size_t step, other;
    size_t cut = cb_suffix(t, n, 0, &step), second = cb_suffix(t, n, 1, &other);
    if (second > cut) { cut = second; step = other; }
    /* After matching the right half we can advance by a period. Remember
     * the overlap only when that period also holds on the left. */
    size_t overlap = 0;
    if (cut <= n - step && !memcmp(t, t + step, cut)) overlap = n - step;
    else step = cut > n - cut ? cut : n - cut + 1;
    size_t known = 0;
    for (size_t at = 0; at <= len - n;) {
        size_t i = cut > known ? cut : known;
        while (i < n && t[i] == s[at + i]) i++;
        if (i < n) { at += i - cut + 1; known = 0; continue; }
        i = cut;
        while (i > known && t[i - 1] == s[at + i - 1]) i--;
        if (i <= known) return (void *)(s + at);
        at += step;
        known = overlap;
    }
    return NULL;
}

#include "rt.h"

/* On Win64 a 16-byte result takes a hidden output pointer. Let an Error
 * and a value of up to four bytes travel together in one register.
 * These are private to the generated code, never part of a floor call. */
#define CB_WIN_PAIR(name, T) typedef struct { int32_t e; T v; } CbWin_##name
CB_WIN_PAIR(i, int32_t);
CB_WIN_PAIR(u, uint32_t);
CB_WIN_PAIR(s, int16_t);
CB_WIN_PAIR(us, uint16_t);
CB_WIN_PAIR(sb, int8_t);
CB_WIN_PAIR(b, uint8_t);
CB_WIN_PAIR(f, float);
#define CbR_i CbWin_i
#define CbR_u CbWin_u
#define CbR_s CbWin_s
#define CbR_us CbWin_us
#define CbR_sb CbWin_sb
#define CbR_b CbWin_b
#define CbR_f CbWin_f
#endif
