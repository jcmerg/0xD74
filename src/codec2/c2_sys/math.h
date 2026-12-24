#include "../../vocoder/dsp_sys/math.h"
#ifndef acosf
static inline float xm_acosf(float x) { return xm_atan2f(mi_sqrtf(1.0f - x * x), x); }
#define acosf(x) xm_acosf(x)
#endif
