/*
 * Static arena behind Codec2's MALLOC / CALLOC / FREE (debug_alloc.h with __EMBEDDED__): the DSP has no heap.
 * codec2_create() is called once per instance and never destroyed, so a bump allocator is enough.
 * TH-D74 DSP project.
 */
#include <stddef.h>
#include <stdint.h>

#ifndef C2_ARENA_BYTES
#define C2_ARENA_BYTES (48 * 1024)
#endif

#ifdef __TMS320C6X__
/* DDR above the image window (link.cmd HIBSS): not loaded or zeroed at boot, so codec2_malloc zeroes each block */
#define C2_ARENA_SECT __attribute__((section(".hibss"), aligned(8)))
#else
#define C2_ARENA_SECT __attribute__((aligned(8)))
#endif

static uint8_t arena[C2_ARENA_BYTES] C2_ARENA_SECT;
static size_t used, peak_req;
static unsigned fails;

void *codec2_malloc(size_t size)
{
    void *p;
    size = (size + 7u) & ~(size_t)7u;
    if (used + size > sizeof arena) { fails++; peak_req = used + size; return 0; }
    p = arena + used;
    used += size;
    { size_t i; for (i = 0; i < size; i++) ((uint8_t *)p)[i] = 0; }   /* as the zero-filled arena this was */
    return p;
}

void *codec2_calloc(size_t nmemb, size_t size)
{
    size_t n = nmemb * size, i;
    uint8_t *p = (uint8_t *)codec2_malloc(n);
    if (p) for (i = 0; i < n; i++) p[i] = 0;
    return p;
}

void codec2_free(void *ptr) { (void)ptr; }

size_t c2_arena_used(void) { return used; }
unsigned c2_arena_fails(void) { return fails; }
