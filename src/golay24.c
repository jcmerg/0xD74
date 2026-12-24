/*
 * Golay(24,12) decoder, see golay24.h.
 */
#include "golay24.h"

#ifdef __TMS320C6X__
#define G_COLD __attribute__((section(".ddrtext"), noinline))
#define G_DATA __attribute__((section(".hirx")))   /* link.cmd HIRX, not zeroed: golay24_init writes it all */
#else
#define G_COLD
#define G_DATA
#endif

/* syndrome -> error pattern (weight <= 3) of Golay(23,12), packed as three 5-bit bit positions (31 = none): 4 KB */
static uint16_t golay_err[2048] G_DATA;
#define GE(a, b, c) ((uint16_t)((a) | (b) << 5 | (c) << 10))
static uint32_t ge_mask(uint16_t v)
{
    uint32_t e = 0;
    int k;
    for (k = 0; k < 3; k++, v >>= 5) if ((v & 31) != 31) e |= 1u << (v & 31);
    return e;
}
static int ready;

static uint32_t golay_rem(uint32_t code)
{
    int i;
    for (i = 22; i >= 11; i--)
        if (code & (1u << i)) code ^= 0xC75u << (i - 11);
    return code & 0x7FF;
}
static int popc(uint32_t v) { int n = 0; while (v) { v &= v - 1; n++; } return n; }

G_COLD void golay24_init(void)
{
    int a, b, c;
    if (ready) return;
    for (a = 0; a < 2048; a++) golay_err[a] = GE(31, 31, 31);
    for (a = 0; a < 23; a++) {
        golay_err[golay_rem(1u << a)] = GE(a, 31, 31);
        for (b = a + 1; b < 23; b++) {
            golay_err[golay_rem((1u << a) | (1u << b))] = GE(a, b, 31);
            for (c = b + 1; c < 23; c++)
                golay_err[golay_rem((1u << a) | (1u << b) | (1u << c))] = GE(a, b, c);
        }
    }
    ready = 1;
}

unsigned golay24_data(uint32_t cw24, int *errs)
{
    uint32_t code = (cw24 >> 1) & 0x7FFFFF, e;
    if (!ready) golay24_init();
    e = ge_mask(golay_err[golay_rem(code)]);
    *errs += popc(e);
    return (code ^ e) >> 11;
}

int golay24_strict(uint32_t cw24, uint16_t *data12)
{
    uint32_t code = (cw24 >> 1) & 0x7FFFFF, e;
    int n;
    if (!ready) golay24_init();
    e = ge_mask(golay_err[golay_rem(code)]);
    code ^= e;
    n = popc(e) + ((popc(code) & 1) != (int)(cw24 & 1));   /* + the parity bit if it disagrees */
    if (n > 3) return -1;
    *data12 = (uint16_t)(code >> 11);
    return n;
}
