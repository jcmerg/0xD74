/* DSP shim <math.h> for xombe (no libm on the DSP): float approximations on top of
   mini_libc (m_*). Double functions are evaluated in float, which is ample for parameter quantization. */
#ifndef XC_SYS_MATH_H
#define XC_SYS_MATH_H
#include "../m_inline.h"            /* exp, log, sqrt inline (0xD74: no calls in the vocoders' loops) */
float m_cosf(float x); float m_sinf(float x); float m_sqrtf(float x); float m_expf(float x);
float m_logf(float x); float m_powf(float x, float y); float m_fabsf(float x);
#ifdef __TI_COMPILER_VERSION__                 /* TI cl6x (xombe's encoder, dsp/Makefile TICC) */
#define __builtin_fabsf(x) _fabsf(x)
#define __builtin_inff()   (1.0f / 0.0f)
#endif
#ifndef M_PI                       /* (codec2/defines.h has its own, a float) */
#define M_PI    3.14159265358979323846
#endif
#define M_SQRT2 1.41421356237309504880
#define M_LN2   0.69314718055994530942
#define INFINITY  (__builtin_inff())
#define NAN       (__builtin_nanf(""))
#define HUGE_VALF INFINITY
#define isfinite(x) __builtin_isfinite(x)
#define isnan(x)    __builtin_isnan(x)
#define isinf(x)    __builtin_isinf(x)
#ifdef __TI_COMPILER_VERSION__   /* 0xD74: always inline, no call in a loop that could share L1P lines with it */
#pragma FUNC_ALWAYS_INLINE(xm_truncf)
#pragma FUNC_ALWAYS_INLINE(xm_floorf)
#pragma FUNC_ALWAYS_INLINE(xm_ceilf)
#pragma FUNC_ALWAYS_INLINE(xm_roundf)
#pragma FUNC_ALWAYS_INLINE(xm_lroundf)
#pragma FUNC_ALWAYS_INLINE(xm_fmodf)
#pragma FUNC_ALWAYS_INLINE(xm_log2f)
#pragma FUNC_ALWAYS_INLINE(xm_exp2f)
#pragma FUNC_ALWAYS_INLINE(xm_log10f)
#pragma FUNC_ALWAYS_INLINE(xm_fmaxf)
#pragma FUNC_ALWAYS_INLINE(xm_fminf)
#endif
static inline float xm_truncf(float x) { return (x > 2.0e9f || x < -2.0e9f) ? x : (float)(long)x; }
static inline float xm_floorf(float x) { float t = xm_truncf(x); return (t > x) ? t - 1.0f : t; }
static inline float xm_ceilf(float x)  { float t = xm_truncf(x); return (t < x) ? t + 1.0f : t; }
static inline float xm_roundf(float x) { return (x >= 0.0f) ? xm_floorf(x + 0.5f) : -xm_floorf(-x + 0.5f); }
static inline long  xm_lroundf(float x) { return (long)xm_roundf(x); }
static inline float xm_fmodf(float x, float y) { return x - y * xm_truncf(x / y); }
static inline float xm_log2f(float x)  { return mi_logf(x) * 1.4426950408889634f; }
static inline float xm_exp2f(float x)  { return mi_expf(x * 0.6931471805599453f); }
static inline float xm_log10f(float x) { return mi_logf(x) * 0.4342944819032518f; }
static inline float xm_fmaxf(float a, float b) { return a > b ? a : b; }
static inline float xm_fminf(float a, float b) { return a < b ? a : b; }
static inline float xm_atan2f(float y, float x)
{   /* |error| < 1e-4 rad */
    float ax = __builtin_fabsf(x), ay = __builtin_fabsf(y), a, s, r;
    if (ax == 0.0f && ay == 0.0f) return 0.0f;
    a = (ax > ay) ? ay / ax : ax / ay; s = a * a;
    r = ((-0.0464964749f * s + 0.15931422f) * s - 0.327622764f) * s * a + a;
    if (ay > ax) r = 1.57079637f - r;
    if (x < 0.0f) r = 3.14159274f - r;
    return (y < 0.0f) ? -r : r;
}
#define sqrtf(x)    mi_sqrtf(x)
#define cosf(x)     mi_cosf(x)
#define sinf(x)     mi_sinf(x)
#define powf(x, y)  m_powf(x, y)
#define expf(x)     mi_expf(x)
#define logf(x)     mi_logf(x)
#define fabsf(x)    __builtin_fabsf(x)     /* inline (a call per use cost the encoder dearly) */
#define floorf(x)   xm_floorf(x)
#define ceilf(x)    xm_ceilf(x)
#define roundf(x)   xm_roundf(x)
#define truncf(x)   xm_truncf(x)
#define lroundf(x)  xm_lroundf(x)
#define hypotf(x, y) mi_sqrtf((x) * (x) + (y) * (y))
#define fmodf(x, y) xm_fmodf(x, y)
#define log2f(x)    xm_log2f(x)
#define exp2f(x)    xm_exp2f(x)
#define log10f(x)   xm_log10f(x)
#define fmaxf(a, b) xm_fmaxf(a, b)
#define fminf(a, b) xm_fminf(a, b)
#define atan2f(y, x) xm_atan2f(y, x)
#define sqrt(x)     ((double)mi_sqrtf((float)(x)))
#define cos(x)      ((double)mi_cosf((float)(x)))
#define sin(x)      ((double)mi_sinf((float)(x)))
#define pow(x, y)   ((double)m_powf((float)(x), (float)(y)))
#define exp(x)      ((double)mi_expf((float)(x)))
#define log(x)      ((double)mi_logf((float)(x)))
#define log2(x)     ((double)xm_log2f((float)(x)))
#define log10(x)    ((double)xm_log10f((float)(x)))
#define exp10(x)    ((double)mi_expf((float)(x) * 2.302585093f))
#define floor(x)    ((double)xm_floorf((float)(x)))
#define ceil(x)     ((double)xm_ceilf((float)(x)))
#define round(x)    ((double)xm_roundf((float)(x)))
#define trunc(x)    ((double)xm_truncf((float)(x)))
#define lround(x)   xm_lroundf((float)(x))
#define fabs(x)     ((double)__builtin_fabsf((float)(x)))
#define fmod(x, y)  ((double)xm_fmodf((float)(x), (float)(y)))
#define fmax(a, b)  ((double)xm_fmaxf((float)(a), (float)(b)))
#define fmin(a, b)  ((double)xm_fminf((float)(a), (float)(b)))
#define atan2(y, x) ((double)xm_atan2f((float)(y), (float)(x)))
#endif
