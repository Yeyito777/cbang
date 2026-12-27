/* Additions to rt.h for MinGW, also used by the compiler itself. */
#ifndef CBANG_RT_WIN_H
#define CBANG_RT_WIN_H
#if !defined(_WIN64) || !defined(__x86_64__)
#error "C! on Windows needs an x86_64 Windows compiler"
#endif
#include <stdint.h>
#include <stddef.h>
#include <string.h>

/* Give rt.h's declaration internal linkage. Define memmem after its GCC
 * optimization pragma so both declarations have the same options. */
static inline void *memmem(const void *, size_t, const void *, size_t);
#include "rt.h"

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

/* One bit in an angle can change which way a procedurally generated river
 * flows. Match the float arithmetic used on x86-64 Linux (glibc 2.39).
 * Adapted from newlib/libm/math/{sf_atan,ef_atan2,kf_tan}.c, fdlibm
 * float conversions by Ian Lance Taylor, Cygnus Support.
 * https://github.com/mirror/newlib-cygwin/tree/1b7c72fdcc4bde7520407d2d3364146f04fb8312/newlib/libm/math
 *
 * Copyright (C) 1993 by Sun Microsystems, Inc. All rights reserved.
 *
 * Developed at SunPro, a Sun Microsystems, Inc. business.
 * Permission to use, copy, modify, and distribute this
 * software is freely granted, provided that this notice
 * is preserved.
 */
#if defined(__GNUC__) && !defined(__clang__)
#pragma GCC push_options
#pragma GCC optimize ("fp-contract=off")
#endif

/* The nonnegative ratio is reduced about 0, 1/2, 1, 3/2 or infinity.
 * Reconstruct the angle with the low part of the corresponding constant
 * before adding its high part. Keep the two polynomial sums separate. */
static inline float cb_win_atan_ratio(float x) {
    if (x < 0x1p-29f) return x;
    float hi, lo;
    if (x < 0.4375f) {
        hi = lo = 0;
    } else if (x < 0.6875f) {
        hi = 0x1.dac67p-2f; lo = 0x1.586ed2p-28f;
        x = (2*x - 1) / (x + 2);
    } else if (x < 1.1875f) {
        hi = 0x1.921fb4p-1f; lo = 0x1.4442dp-25f;
        x = (x - 1) / (x + 1);
    } else if (x < 2.4375f) {
        hi = 0x1.f730bcp-1f; lo = 0x1.281f68p-25f;
        x = (x - 1.5f) / (1 + 1.5f*x);
    } else {
        hi = 0x1.921fb4p+0f; lo = 0x1.4442dp-24f;
        x = -1 / x;
    }
    float z = x*x, w = z*z;
    float odd = z * (0x1.555556p-2f + w*(0x1.24924ap-3f + w*(0x1.745cdcp-4f +
                w*(0x1.10d66ap-4f + w*(0x1.97b4b2p-5f + w*0x1.0ad3aep-6f)))));
    float even = w * (-0x1.99999ap-3f + w*(-0x1.c71c7p-4f + w*(-0x1.3b0f2ap-4f +
                 w*(-0x1.dde2d6p-5f - w*0x1.2b4442p-5f))));
    return hi - ((x*(odd + even) - lo) - x);
}

static inline float cb_win_atan2f(float y, float x) {
    const float pi = 0x1.921fb6p+1f, pi_lo = -0x1.777a5cp-24f;
    if (isnan(x) || isnan(y)) return x + y;
    if (isinf(y)) {
        float angle = isinf(x) ? (x < 0 ? 0.75f*pi : 0.25f*pi) : 0.5f*pi;
        return copysignf(angle, y);
    }
    if (y == 0 || isinf(x)) return copysignf(signbit(x) ? pi : 0, y);
    /* At 2^25 the ratio's angle rounds to pi/2. Compare in double to
     * avoid both overflow and a division by zero for the vertical axis. */
    float a = fabsf(y), b = fabsf(x);
    if (!b) return copysignf(0.5f*pi, y);
    float angle = a >= 0x1p25 * b ? 0.5f*pi : cb_win_atan_ratio(a/b);
    if (x < 0) angle = pi - (angle - pi_lo);
    return copysignf(angle, y);
}

/* The primary interval, including the transform near pi/4. Outside it
 * keep the system library's full argument reduction. */
static inline float cb_win_tanf(float value) {
    float x = fabsf(value);
    if (x < 0x1p-28f) return value;
    if (!(x <= 0x1.921fb4p-1f)) return tanf(value);
    int near_edge = x >= 0x1.59428p-1f;
    if (near_edge) x = (0x1.921fb4p-1f - x) + 0x1.4442dp-25f;
    float z = x*x, w = z*z, cube = x*z;
    float a = 0x1.111112p-3f + w*(0x1.664f48p-6f + w*(0x1.d6d22cp-9f +
              w*(0x1.344d9p-11f + w*(0x1.47e88ap-14f - w*0x1.375cbep-16f))));
    float b = z * (0x1.ba1ba2p-5f + w*(0x1.226e3ep-7f + w*(0x1.7dbc9p-10f +
              w*(0x1.026f72p-12f + w*(0x1.2b80f4p-14f + w*0x1.b2a708p-16f)))));
    float r = z*(cube*(a+b)) + 0x1.555556p-2f*cube;
    float t = x + r;
    if (near_edge) t = 1 - 2*(x - (t*t/(t+1) - r));
    return copysignf(t, value);
}

/* Sine on all finite float inputs. Coefficients, reduction table and
 * algorithm adapted from Arm Optimized Routines v21.02,
 * https://github.com/ARM-software/optimized-routines/tree/v21.02/math
 * sinf.c and sincosf_data.c, Copyright (c) 2018-2019, Arm Limited.
 * sincosf.h, Copyright (c) 2018, Arm Limited.
 *
 * MIT License
 *
 * Copyright (c) 1999-2019, Arm Limited.
 *
 * Permission is hereby granted, free of charge, to any person obtaining a copy
 * of this software and associated documentation files (the "Software"), to deal
 * in the Software without restriction, including without limitation the rights
 * to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
 * copies of the Software, and to permit persons to whom the Software is
 * furnished to do so, subject to the following conditions:
 *
 * The above copyright notice and this permission notice shall be included in all
 * copies or substantial portions of the Software.
 *
 * THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
 * IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
 * FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
 * AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
 * LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
 * OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE
 * SOFTWARE.
 */
static inline float cb_win_sinf(float value) {
    if (!isfinite(value)) return value - value;
    double x = fabsf(value);
    if (x < 0x1p-12) return value;
    unsigned quadrant;
    if (x < 120) {
        quadrant = (unsigned)(x * 0x1.45f306dc9c883p-1 + 0.5);
        x -= quadrant * 0x1.921fb54442d18p+0;
    } else {
        /* A window of 96 bits of 4/pi, selected by the input exponent.
         * The high two bits of the product below count quarter turns,
         * the remaining 62 give the fraction of a quarter turn. */
        static const uint32_t digits[24] = {
            0xa2, 0xa2f9, 0xa2f983, 0xa2f9836e, 0xf9836e4e, 0x836e4e44,
            0x6e4e4415, 0x4e441529, 0x441529fc, 0x1529fc27, 0x29fc2757, 0xfc2757d1,
            0x2757d1f5, 0x57d1f534, 0xd1f534dd, 0xf534ddc0, 0x34ddc0db, 0xddc0db62,
            0xc0db6295, 0xdb629599, 0x6295993c, 0x95993c43, 0x993c4390, 0x3c439041
        };
        uint32_t bits = (uint32_t)cb_float_bits(value);
        const uint32_t *d = digits + ((bits >> 26) & 15);
        uint64_t m = ((bits & 0x7fffff) | 0x800000) << ((bits >> 23) & 7);
        uint64_t product = (m*d[0] << 32) + m*d[4] + (m*d[8] >> 32);
        quadrant = (unsigned)((product + (UINT64_C(1) << 61)) >> 62);
        x = (int64_t)(product - ((uint64_t)quadrant << 62)) * 0x1.921fb54442d18p-62;
    }
    /* The residual lies in [-pi/4, pi/4]. Odd quadrants need cosine. */
    double z = x*x;
    if (quadrant & 1) {
        double tail = -0x1.6c087e89a359dp-10 + z*0x1.99343027bf8c3p-16;
        x = (1 - z*0x1.ffffffd0c621cp-2) + z*z*0x1.55553e1068f19p-5 + z*z*z*tail;
    } else {
        double tail = 0x1.1107605230bc4p-7 - z*0x1.994eb3774cf24p-13;
        x = (x - x*z*0x1.555545995a603p-3) + x*z*z*tail;
    }
    return (((quadrant >> 1) & 1) ^ (value < 0)) ? (float)-x : (float)x;
}

#define sinf cb_win_sinf

#if defined(__GNUC__) && !defined(__clang__)
#pragma GCC pop_options
#endif
#define atan2f cb_win_atan2f
#define tanf cb_win_tanf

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
