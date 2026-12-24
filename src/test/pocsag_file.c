/* Decode POCSAG from a 48 kHz mono WAV (FM discriminator) with pocsag_rx and print the pages.
 *   pocsag_file in.wav [-n noise_rms] [-i]      (-i inverts, -n adds gaussian noise)
 *   pocsag_file -z seconds [-n noise_rms]       noise only: must decode nothing */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>
#include "../pocsag_rx.h"

static int npages;
static const char *rname[3] = { "512", "1200", "2400" };
static void cb(void *c, const pocsag_msg_t *m)
{
    (void)c;
    npages++;
    printf("  page @%s: RIC %u func %d %s, %d corrected, %d bad codewords: \"%s\"\n", rname[m->rate], m->ric, m->func,
           m->numeric ? "numeric" : "alpha", m->errs, m->bad, m->text);
}

static uint32_t ns = 99;
static double gauss(void)
{
    double u1, u2;
    ns = ns * 1664525u + 1013904223u; u1 = ((ns >> 8) + 1.0) / 16777217.0;
    ns = ns * 1664525u + 1013904223u; u2 = (ns >> 8) / 16777216.0;
    return sqrt(-2 * log(u1)) * cos(2 * M_PI * u2);
}

int main(int argc, char **argv)
{
    static pocsag_rx_t p;
    double noise = 0, zs = 0;
    int inv = 0, i, k;
    const char *path = 0;
    FILE *f = 0;
    int16_t b[24];
    for (i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "-n") && i + 1 < argc) noise = atof(argv[++i]);
        else if (!strcmp(argv[i], "-z") && i + 1 < argc) zs = atof(argv[++i]);
        else if (!strcmp(argv[i], "-i")) inv = 1;
        else path = argv[i];
    }
    pocsag_rx_init(&p, cb, 0);
    if (zs > 0) {
        if (noise == 0) noise = 3000;
        for (long n = 0; n < (long)(zs * 2000); n++) {
            for (k = 0; k < 24; k++) b[k] = (int16_t)(noise * gauss());
            pocsag_rx_process(&p, b, 24);
        }
    } else {
        char hdr[44];
        if (!path || !(f = fopen(path, "rb")) || fread(hdr, 1, 44, f) != 44) { fprintf(stderr, "usage: see source\n"); return 2; }
        while (fread(b, 2, 24, f) == 24) {
            for (k = 0; k < 24; k++) {
                double v = b[k] * (inv ? -1.0 : 1.0) + (noise ? noise * gauss() : 0);
                b[k] = (int16_t)(v > 32767 ? 32767 : v < -32768 ? -32768 : v);
            }
            pocsag_rx_process(&p, b, 24);
        }
        pocsag_rx_restart(&p);
    }
    for (k = 0; k < POCSAG_NRATES; k++)
        printf("%s bit/s: syncs %u codewords %u corrected bits %u uncorrectable %u pages %u\n", rname[k],
               p.sl[k].n_sync, p.sl[k].n_cw, p.sl[k].n_corr, p.sl[k].n_bad, p.sl[k].n_msg);
    printf("pages: %d\n", npages);
    return 0;
}
