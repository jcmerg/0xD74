/* Minimal freestanding replacements for the libc/libm functions the vocoder code uses.
 * Names are macro-mapped (cosf -> m_cosf, ...) so the same code can be built
 * on the host next to the system libm for comparison. */
#ifndef MINI_LIBC_H
#define MINI_LIBC_H

/* float constants: keeps the expressions in single precision (no software
   double divide on the C674x) */
#undef M_PI
#define M_PI 3.14159265358979f
#undef M_SQRT2
#define M_SQRT2 1.41421356237309f
#undef M_E
#define M_E 2.71828182845905f

#include "m_inline.h"

float m_cosf(float x);
float m_sinf(float x);
void  m_sincosf(float x, float *s, float *c);
float m_sqrtf(float x);
float m_expf(float x);
float m_logf(float x);
float m_powf(float x, float y);
float m_fabsf(float x);
int   m_rand(void);
void  m_srand(unsigned s);

#undef cosf
#undef sinf
#undef sqrtf
#undef powf
#undef fabsf
#undef exp
#undef log
#undef rand
#undef RAND_MAX
#define cosf(x)    mi_cosf(x)
#define sinf(x)    mi_sinf(x)
#define sqrtf(x)   mi_sqrtf(x)
#define powf(x, y) m_powf(x, y)
#define fabsf(x)   m_fabsf(x)
#define exp(x)     (mi_expf((float)(x)))          /* float, not double: see BigGamma in ambe3600x2450.c */
#define log(x)     (mi_logf((float)(x)))
#define rand()     m_rand()
#define RAND_MAX   0x7FFF
#define printf(...)        ((void)0)
#define sprintf(s, ...)    ((void)((s)[0] = 0))

#endif
