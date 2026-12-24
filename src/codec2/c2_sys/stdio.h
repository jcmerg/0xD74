/* DSP shim <stdio.h> for the vendored Codec2 subset: file I/O only appears in debug / feature-dump helpers
   that the TH-D74 build never calls */
#ifndef C2_SYS_STDIO_H
#define C2_SYS_STDIO_H
#include <stddef.h>
typedef struct c2_file FILE;
#define stderr ((FILE *)0)
#define stdout ((FILE *)0)
#define fopen(n, m)          ((FILE *)0)
#define fclose(f)            ((void)(f), 0)
#define fread(p, s, n, f)    ((size_t)0)
#define fwrite(p, s, n, f)   ((size_t)0)
#define fprintf(...)         ((void)0)
#define printf(...)          ((void)0)
#define fputc(c, f)          ((void)0)
#define fputs(s, f)          ((void)0)
#endif
