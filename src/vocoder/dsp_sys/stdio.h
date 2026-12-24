/* DSP shim <stdio.h>: xombe prints only from debug helpers */
#ifndef XC_SYS_STDIO_H
#define XC_SYS_STDIO_H
#include <stddef.h>
#define stderr ((void *)0)
#define stdout ((void *)0)
#define fprintf(...)  ((void)0)
#define printf(...)   ((void)0)
#define fputc(c, f)   ((void)0)
#define fputs(s, f)   ((void)0)
#define fwrite(p, s, n, f) ((size_t)0)
#endif
