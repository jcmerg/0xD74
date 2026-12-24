/* Freestanding float math for the DSP vocoder (single precision, ~1e-6 rel). */
#include <stdint.h>
#include "mini_libc.h"
#include "m_inline.h"

#define PI_F      3.14159265358979f
#define TWO_PI_F  6.28318530717959f
#define INV_2PI_F 0.159154943091895f
#define LN2_F     0.693147180559945f

/* sin, cos: vocoder/m_inline.h */
void m_sincosf(float x, float *s, float *c) { mi_sincosf(x, s, c); }
float m_sinf(float x) { return mi_sinf(x); }
float m_cosf(float x) { return mi_cosf(x); }

float m_fabsf(float x) { return x < 0 ? -x : x; }

/* exp, log, sqrt: vocoder/m_inline.h (the callers use those inline) */
float m_sqrtf(float x) { return mi_sqrtf(x); }
float m_expf(float x) { return mi_expf(x); }
float m_logf(float x) { return mi_logf(x); }

float m_powf(float x, float y)
{
    if (x <= 0) return 0;
    return m_expf(y * m_logf(x));
}

#ifdef __TI_COMPILER_VERSION__
/* float division for the TI build: cl6x calls the RTS's exact (integer, ~150-cycle, IEEE-rounded) __c6xabi_divf for
   every a / b even with --fp_mode=relaxed. This replaces the RTS one (objects link before rts6740_elf.lib) with an
   _rcpsp estimate plus two Newton steps (~1 ulp); the RTS's exact division made xombe's decoder step 1-2 take 134k
   instead of 50k cycles */
#include <c6x.h>
float __c6xabi_divf(float a, float b)
{
    float r = _rcpsp(b);
    r = r * (2.0f - b * r);
    r = r * (2.0f - b * r);
    return a * r;
}
#endif

static uint32_t rng = 0x2545F491u;
int m_rand_const;
int m_rand(void) { if (m_rand_const) return 16384; rng = rng * 1103515245u + 12345u; return (int)((rng >> 16) & 0x7FFF); }
void m_srand(unsigned s) { rng = s; }

