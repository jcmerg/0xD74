/* Decode NXDN48 from a 48 kHz mono WAV (FM discriminator, e.g. sdr_fm.py output scaled 1 LSB = 1 Hz) with
 * nxdn_rx, and report per frame: timing, level fit (gain -> outer deviation, offset -> carrier offset),
 * LICH / SACCH / FACCH results, symbol spread around the 4 ideal levels, voice ECC corrections.
 *   nxdn_file in.wav [hz_per_lsb]      (default 1.0: sample value = instantaneous frequency in Hz) */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>
#include "../nxdn_rx.h"
#include "ambe_xo.h"

static long vframes, ecc_sum, ecc_bad;
static void vcb(void *c, char fr[4][24])
{
    char d[49];
    int e;
    (void)c;
    e = ambe_xo_bits(fr, d);
    vframes++; ecc_sum += e; if (e > 3) ecc_bad++;
}
static void ccb(void *c, int k, unsigned s, unsigned d, int g, int ran)
{
    (void)c;
    printf("  call %s: %u -> %s%u RAN %d\n", k == 0 ? "header" : k == 1 ? "late entry" : "end", s, g ? "TG " : "", d, ran);
}

int main(int argc, char **argv)
{
    static nxdn_rx_t nx;
    FILE *f;
    char hdr[44];
    double hz = argc > 2 ? atof(argv[2]) : 1.0;
    int16_t b[24];
    long n = 0;
    uint32_t last_ready = 0, frames = 0;
    double spread_sum = 0; long spread_n = 0;
    if (argc < 2) { fprintf(stderr, "usage: nxdn_file in.wav [hz_per_lsb]\n"); return 2; }
    f = fopen(argv[1], "rb");
    if (!f || fread(hdr, 1, 44, f) != 44) return 2;
    nxdn_rx_init(&nx, vcb, ccb, 0);
    while (fread(b, 2, 24, f) == 24) {
        uint32_t lich_ok = nx.n_lich_ok, sacch_ok = nx.n_sacch_ok;
        int was_ready = nx.ready;
        float g = nx.g, c = nx.c;
        uint32_t ts = nx.ts;
        nxdn_rx_process(&nx, b, 24);
        if (nx.ready && !was_ready) {
            /* frame complete: symbol spread with its own level fit */
            int k; double sp = 0;
            for (k = 0; k < NXDN_SYMS - NXDN_SYNC_SYMS; k++) {
                double u = (nx.sv[k] - nx.c) / nx.g, s = u >= 2 ? 3 : u >= 0 ? 1 : u >= -2 ? -1 : -3;
                sp += (u - s) * (u - s);
            }
            sp = sqrt(sp / (NXDN_SYMS - NXDN_SYNC_SYMS));
            spread_sum += sp; spread_n++;
            frames++;
            printf("frame @%7.3fs  dT %5.1f ms  outer dev %6.0f Hz  offset %+5.0f Hz  rms symbol error %.3f (x inner level)",
                   n / 48000.0, last_ready ? (nx.ts - last_ready) / 12.0 : 0.0, fabs(nx.g) * 3 * hz, nx.c * hz, sp);
            last_ready = nx.ts;
            while (nxdn_rx_service(&nx));
            printf("  LICH %s SACCH %s lich %02X\n", nx.n_lich_ok != lich_ok ? "ok " : "BAD",
                   nx.n_sacch_ok != sacch_ok ? "ok " : "BAD", nx.lich);
        } else while (nxdn_rx_service(&nx));
        (void)g; (void)c; (void)ts;
        n += 24;
    }
    printf("%.1f s: frames %u, LICH ok %u bad %u, SACCH ok %u bad %u, FACCH ok %u bad %u, voice frames %ld "
           "(ECC corrections %ld, frames with >3 %ld), mean rms symbol error %.3f\n",
           n / 48000.0, frames, nx.n_lich_ok, nx.n_lich_bad, nx.n_sacch_ok, nx.n_sacch_bad, nx.n_facch_ok, nx.n_facch_bad,
           vframes, ecc_sum, ecc_bad, spread_n ? spread_sum / spread_n : 0.0);
    return 0;
}
