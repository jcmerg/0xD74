/* DSP shim <ctype.h> */
#ifndef C2_SYS_CTYPE_H
#define C2_SYS_CTYPE_H
#define tolower(c) (((c) >= 'A' && (c) <= 'Z') ? (c) + 32 : (c))
#define toupper(c) (((c) >= 'a' && (c) <= 'z') ? (c) - 32 : (c))
#endif
