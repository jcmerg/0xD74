/* DSP shim <stdlib.h>: allocations go to the static Codec2 arena (c2_alloc.c) */
#ifndef C2_SYS_STDLIB_H
#define C2_SYS_STDLIB_H
#include <stddef.h>
void *codec2_malloc(size_t size);
void *codec2_calloc(size_t nmemb, size_t size);
void  codec2_free(void *ptr);
#define malloc(s)     codec2_malloc(s)
#define calloc(n, s)  codec2_calloc(n, s)
#define free(p)       codec2_free(p)
#define abs(x)        __builtin_abs(x)
#define exit(c)       ((void)(c))
#define abort()       ((void)0)
#endif
