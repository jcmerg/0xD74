/* DSP shim <stdlib.h>: no heap; xombe never allocates (all state is the caller's) */
#ifndef XC_SYS_STDLIB_H
#define XC_SYS_STDLIB_H
#include <stddef.h>
#define abs(x)        __builtin_abs(x)
#define labs(x)       __builtin_labs(x)
#define calloc(n, s)  ((void *)0)
#define malloc(s)     ((void *)0)
#define free(p)       ((void)(p))
#define abort()       ((void)0)
#endif
