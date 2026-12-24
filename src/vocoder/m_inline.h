/* exp, log, sqrt, sin, cos and the division of mini_libc as inline functions (0xD74). The vocoders call them in loops; as calls they could
   share L1P lines with their caller (the C674x L1P is direct-mapped, 32 KB) and then miss on every call: measured
   2026-12-22, a decoder step 3x slower after the encoder's code moved. mini_libc.c's m_* functions and its
   __c6xabi_divf are these same functions, so the results do not change. */
#ifndef M_INLINE_H
#define M_INLINE_H
#include <stdint.h>
#ifdef __TI_COMPILER_VERSION__
#include <c6x.h>
#pragma FUNC_ALWAYS_INLINE(mi_expf)           /* a static inline may still become a call (cl6x 8.5: in xombe's */
#pragma FUNC_ALWAYS_INLINE(mi_logf)           /* enhance loop), and then the L1P conflict is back */
#pragma FUNC_ALWAYS_INLINE(mi_sqrtf)
#pragma FUNC_ALWAYS_INLINE(mi_divf)
#pragma FUNC_ALWAYS_INLINE(mi_sincosf)
#pragma FUNC_ALWAYS_INLINE(mi_sinf)
#pragma FUNC_ALWAYS_INLINE(mi_cosf)
#endif

#define M_INLINE_LN2 0.693147180559945f

static inline float mi_expf(float x)
{
    union { float f; uint32_t u; } v;
    float n, r, p;
    if (x > 88.0f) x = 88.0f;
    if (x < -87.0f) return 0.0f;
    n = (float)(int)(x * 1.44269504f + (x >= 0 ? 0.5f : -0.5f));
    r = x - n * M_INLINE_LN2;                  /* |r| <= ln2/2 */
    p = 1.0f + r * (1.0f + r * (0.5f + r * (1.6666667e-1f + r * (4.1666667e-2f +
              r * (8.3333333e-3f + r * 1.3888889e-3f)))));
    v.u = (uint32_t)((int)n + 127) << 23;
    return p * v.f;
}

static inline float mi_logf(float x)
{
    union { float f; uint32_t u; } v;
    int e;
    float m, t, t2;
    if (x <= 0) return -1e30f;
    v.f = x;
    e = (int)((v.u >> 23) & 0xFF) - 127;
    v.u = (v.u & 0x007FFFFFu) | 0x3F800000u;  /* m in [1,2) */
    m = v.f;
    if (m > 1.41421356f) { m *= 0.5f; e++; }
#ifdef __TI_COMPILER_VERSION__                /* (m - 1) / (m + 1) as the build's __c6xabi_divf computes it */
    {
        float b = m + 1.0f, q = _rcpsp(b);
        q = q * (2.0f - b * q);
        q = q * (2.0f - b * q);
        t = (m - 1.0f) * q;
    }
#else
    t = (m - 1.0f) / (m + 1.0f);               /* atanh series */
#endif
    t2 = t * t;
    return 2.0f * t * (1.0f + t2 * (0.33333333f + t2 * (0.2f + t2 * (0.14285714f + t2 * 0.11111111f))))
           + (float)e * M_INLINE_LN2;
}

static inline float mi_sqrtf(float x)
{
    union { float f; uint32_t u; } v;
    float y;
    if (x <= 0) return 0;
    v.f = x;
    v.u = 0x5F3759DFu - (v.u >> 1);           /* 1/sqrt initial guess */
    y = v.f;
    y = y * (1.5f - 0.5f * x * y * y);
    y = y * (1.5f - 0.5f * x * y * y);
    y = y * (1.5f - 0.5f * x * y * y);
    return x * y;
}

/* a / b; on the DSP as the build's __c6xabi_divf computes it (mini_libc.c), without the call */
static inline float mi_divf(float a, float b)
{
#ifdef __TI_COMPILER_VERSION__
    float r = _rcpsp(b);
    r = r * (2.0f - b * r);
    r = r * (2.0f - b * r);
    return a * r;
#else
    return a / b;
#endif
}

/* sin and cos, max error ~1e-7: x wrapped to [-pi, pi], reflected into [-pi/2, pi/2], two polynomials */
static inline void mi_sincosf(float x, float *s, float *c)
{
    float k = x * 0.159154943091895f, r, cs = 1.0f, x2;
    int n = (int)(k >= 0 ? k + 0.5f : k - 0.5f);
    r = x - (float)n * 6.28318530717959f;          /* [-pi, pi] */
    /* sin(pi - r) = sin r, cos(pi - r) = -cos r */
    if (r > 0.5f * 3.14159265358979f) { r = 3.14159265358979f - r; cs = -1.0f; }
    else if (r < -0.5f * 3.14159265358979f) { r = -3.14159265358979f - r; cs = -1.0f; }
    x2 = r * r;
    *c = cs * (1.0f + x2 * (-0.5f + x2 * (4.1666664e-2f + x2 * (-1.3888664e-3f +
               x2 * (2.4800802e-5f + x2 * (-2.7538346e-7f + x2 * 2.0e-9f))))));
    *s = r * (1.0f + x2 * (-1.6666667e-1f + x2 * (8.3333310e-3f + x2 * (-1.9840874e-4f +
              x2 * (2.7525562e-6f + x2 * -2.3889859e-8f)))));
}

static inline float mi_sinf(float x) { float s, c; mi_sincosf(x, &s, &c); return s; }
static inline float mi_cosf(float x) { float s, c; mi_sincosf(x, &s, &c); return c; }

#endif
