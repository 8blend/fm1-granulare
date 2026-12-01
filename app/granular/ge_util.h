/* SPDX-License-Identifier: GPL-3.0-only
 * Utility condivise del motore granulare: RNG, conversioni, scale. */
#ifndef GE_UTIL_H
#define GE_UTIL_H

#include <stdint.h>

/* Su FM-1 il codice e le tabelle usati dall'interrupt audio devono stare in
 * RAM (la flash può essere in scrittura). Rilevato dalla presenza dell'SDK. */
#if defined(__has_include)
#if __has_include("fm1.h") && !defined(FM1_HOST_TEST)
#define GE_TARGET_FM1 1
#endif
#endif
#ifdef GE_TARGET_FM1
#define GE_AUDIO_CODE __attribute__((section(".volatile_ram_code"), used))
#define GE_AUDIO_DATA __attribute__((section(".volatile_ram.fm1"), aligned(4)))
#else
#define GE_AUDIO_CODE
#define GE_AUDIO_DATA
#endif

#define GE_PI 3.14159265358979f

static inline __attribute__((always_inline)) float ge_clampf(float x, float lo, float hi)
{
    return x < lo ? lo : (x > hi ? hi : x);
}

/* xorshift32: veloce, deterministico, mai zero. */
static inline __attribute__((always_inline)) uint32_t ge_rand_u32(uint32_t *state)
{
    uint32_t x = *state;
    x ^= x << 13;
    x ^= x >> 17;
    x ^= x << 5;
    *state = x;
    return x;
}

/* Uniforme in [-1, 1). */
static inline __attribute__((always_inline)) float ge_rand_bi(uint32_t *state)
{
    return (float)(int32_t)ge_rand_u32(state) * (1.0f / 2147483648.0f);
}

/* Uniforme in [0, 1). */
static inline __attribute__((always_inline)) float ge_rand_uni(uint32_t *state)
{
    return (float)(ge_rand_u32(state) >> 8) * (1.0f / 16777216.0f);
}

/* 2^(x) approssimato (errore < 0.1 cent nel range usato), senza libm. */
static inline __attribute__((always_inline)) float ge_exp2f(float x)
{
    if (x < -30.0f) return 0.0f;
    if (x > 30.0f) x = 30.0f;
    int32_t i = (int32_t)(x < 0.0f ? x - 1.0f : x); /* floor */
    float f = x - (float)i;
    /* polinomio minimax di 5° grado per 2^f, f in [0,1) */
    float p = 1.0f + f * (0.693147182f + f * (0.240226507f + f * (0.0555041087f +
              f * (0.00961812911f + f * (0.00133335581f + f * 0.000154035304f)))));
    union { float f; int32_t i; } u;
    u.i = (i + 127) << 23;
    return p * u.f;
}

/* 1/sqrt(x) per x > 0 (due passi di Newton, errore < 1e-5) */
static inline __attribute__((always_inline)) float ge_rsqrtf(float x)
{
    union { float f; uint32_t i; } u = { x };
    u.i = 0x5f3759dfu - (u.i >> 1);
    float y = u.f;
    y = y * (1.5f - 0.5f * x * y * y);
    y = y * (1.5f - 0.5f * x * y * y);
    return y;
}

static inline __attribute__((always_inline)) float ge_semitones_to_ratio(float semitones)
{
    return ge_exp2f(semitones * (1.0f / 12.0f));
}

/* Saturazione morbida (approssimazione di tanh), satura a ±1 oltre |x|=3. */
static inline __attribute__((always_inline)) float ge_soft_clip(float x)
{
    if (x > 3.0f) return 1.0f;
    if (x < -3.0f) return -1.0f;
    float x2 = x * x;
    return x * (27.0f + x2) / (27.0f + 9.0f * x2);
}

/* sin(x) per x in [0, pi/2], errore < 2e-4 */
static inline __attribute__((always_inline)) float ge_sin_q(float x)
{
    float x2 = x * x;
    return x * (1.0f - x2 * (1.0f / 6.0f - x2 * (1.0f / 120.0f - x2 * (1.0f / 5040.0f))));
}

/* x mod y per y > 0, risultato in [0, y) */
static inline __attribute__((always_inline)) float ge_fmodf(float x, float y)
{
    float q = x / y;
    int32_t i = (int32_t)q;
    if ((float)i > q) --i;
    float r = x - (float)i * y;
    if (r < 0.0f) r += y;
    if (r >= y) r -= y;
    return r;
}

/* ---- Scale (maschere a 12 bit, bit 0 = tonica) ---- */
enum ge_scale {
    GE_SCALE_CHROMATIC,
    GE_SCALE_MAJOR,
    GE_SCALE_MINOR,
    GE_SCALE_PENTA_MAJOR,
    GE_SCALE_PENTA_MINOR,
    GE_SCALE_FIFTHS,     /* tonica + quinta: utile per texture "aperte" */
    GE_SCALE_OCTAVES,
    GE_SCALE_COUNT
};

/* Quantizza un valore in semitoni (rispetto alla tonica) al grado di scala
 * più vicino. Restituisce semitoni interi. */
int ge_scale_quantize(float semitones, unsigned scale);

#endif
