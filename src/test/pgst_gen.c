/* Batches for the pager hotspot ring (hook_sim SIM_PGST), as UniPager sends them: 68 bytes per batch, MSB first.
 *   pgst_gen out.bin ric:text [ric:text ...] */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "../pocsag_tx.h"

int main(int argc, char **argv)
{
    FILE *f;
    int a, i, n, nb = 0;
    if (argc < 3 || !(f = fopen(argv[1], "wb"))) { fprintf(stderr, "usage: pgst_gen out.bin ric:text ...\n"); return 2; }
    for (a = 2; a < argc; a++) {
        uint32_t cw[64];
        char *t = strchr(argv[a], ':');
        if (!t) return 2;
        n = pocsag_tx_codewords((uint32_t)strtoul(argv[a], 0, 10), 3, t + 1, (int)strlen(t + 1), cw, 64);
        if (n <= 0 || n % 17) { fprintf(stderr, "codewords %d\n", n); return 1; }
        for (i = 0; i < n; i++) { uint8_t b[4] = { cw[i] >> 24, cw[i] >> 16, cw[i] >> 8, cw[i] }; fwrite(b, 1, 4, f); }
        nb += n / 17;
    }
    fclose(f);
    printf("%d batches\n", nb);
    return 0;
}
