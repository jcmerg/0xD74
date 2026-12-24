/* Reference for measurements: our wake-up CSBK (dup 2, MS sync, CC 1) as baseband
 *   csbk_wave [csbko [tag bal]] > wave.raw      (int16, outer level = 3000; burst hex on stderr)
 *   csbk_wave csbko tag all         -> hex of the wake burst for bal 0..255 (then |level sum|), one per line on stdout */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "../dmr_tx.h"
static void v(void *c, char d[49]) { (void)c; memset(d, 0, 49); }
int main(int argc, char **argv) {
    static dmr_tx_t t, u; static int16_t w[144 * 10 * 8]; uint8_t b[33]; int i;
    t.src = 1234567; t.dst = 9990; t.flco = 0; t.cc = 1; t.dup = 2; t.n_wake = 40; t.n_hdr = 3; t.n_term = 2; t.voice = v; t.amp = 3000;
    t.csbko = argc > 1 ? (int)strtol(argv[1], NULL, 0) : 0;
    t.tag = argc > 2 ? (int)strtol(argv[2], NULL, 0) : 0;
    if (argc > 3 && !strcmp(argv[3], "all")) {
        int n;
        for (n = 0; n < 256; n++) {
            u = t; dmr_tx_start(&u); u.bal = n; dmr_tx_next_burst(&u, b);
            for (i = 0; i < 33; i++) printf("%02x", b[i]);
            printf(" %d\n", dmr_tx_wake_sum(&t, n));
        }
        return 0;
    }
    u = t;
    if (argc > 3) u.bal = atoi(argv[3]); dmr_tx_start(&u); dmr_tx_next_burst(&u, b);
    for (i = 0; i < 33; i++) fprintf(stderr, "%02x", b[i]);
    fprintf(stderr, "\n");
    if (argc > 3) t.bal = atoi(argv[3]); dmr_tx_start(&t);
    dmr_tx_render(&t, w, 144 * 10 * 8);
    fwrite(w, 2, 144 * 10 * 8, stdout);
    return 0;
}
