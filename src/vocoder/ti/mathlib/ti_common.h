/* 0xD74: what MATHLIB's inline functions (sinsp_i.h, cossp_i.h) need from its common.h, for TI's cl6x (intrinsics
   built in) and for the host build (the intrinsics as plain C: _spint rounds to nearest, as the DSP's default
   rounding mode does). */
#ifndef TI_MATHLIB_COMMON_H
#define TI_MATHLIB_COMMON_H

#ifndef __TI_COMPILER_VERSION__
#include <math.h>
static inline float _fabsf(float x) { return fabsf(x); }
static inline int _spint(float x) { return (int)lrintf(x); }
#endif

#endif
