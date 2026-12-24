/* p25_test in48k.wav truth.bin [-i]: dmr_rx front end + p25_rx; IMBE frames compared bit-exact with the
   generator's truth (tools/p25_gen.py), in order (a lost frame shows as a shortfall, not a cascade) */
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include "../dmr_rx.h"
#include "../p25_rx.h"
static dmr_rx_t fe; static p25_rx_t pr;
static unsigned char ref[40000][88]; static int nref, vi, vmatch, verr;
static void vcb(void *c, const char d[88], int e)
{
    int k;
    (void)c;
    verr += e;
    /* resync to the reference: the next frame matching within a short window */
    for (k = vi; k < nref && k < vi + 400; k++) if (!memcmp(d, ref[k], 88)) { vmatch++; vi = k + 1; return; }
}
static void ccb(void *c, int k, int lcf, uint32_t s, uint32_t d, int nac)
{ (void)c; printf("CALL kind %d lcf %d src %u dst %u nac %03X\n", k, lcf, s, d, nac); }
int main(int argc, char **argv)
{
    FILE *in = fopen(argv[1], "rb"); char id[4]; unsigned sz; int16_t b[24]; int inv = argc > 3, nv = 0, last_lc = -1;
    if (!in) return 1;
    fseek(in, 12, SEEK_SET);
    for (;;) { if (fread(id, 1, 4, in) != 4 || fread(&sz, 4, 1, in) != 1) return 1; if (!memcmp(id, "data", 4)) break; fseek(in, sz, SEEK_CUR); }
    { FILE *r = fopen(argv[2], "rb"); if (!r) return 1; nref = (int)fread(ref, 88, 40000, r); fclose(r); }
    dmr_rx_init(&fe, 0, 0, 0); fe.dmr_off = 1;
    if (p25_rx_init(&pr, &fe, vcb, ccb, 0) < 0) return 2;
    while (fread(b, 2, 24, in) == 24) {
        if (inv) for (int i = 0; i < 24; i++) b[i] = (int16_t)-b[i];
        dmr_rx_process(&fe, b, 24); p25_rx_block(&pr); p25_rx_service(&pr);
        (void)nv; (void)last_lc;
    }
    printf("syncs %u nid ok %u bad %u guess %u fly %u | hdu %u ldu1 %u ldu2 %u tdu %u tdulc %u other %u | imbe %u errs %u | lc ok %u bad %u enc %u tadj %u\n",
           pr.n_sync, pr.n_nid_ok, pr.n_nid_bad, pr.n_nid_guess, pr.n_fly, pr.n_hdu, pr.n_ldu1, pr.n_ldu2, pr.n_tdu, pr.n_tdulc,
           pr.n_other, pr.n_imbe, pr.n_imbe_errs, pr.n_lc_ok, pr.n_lc_bad, pr.n_enc, pr.n_tadj);
    printf("IMBE frames bit-exact vs truth: %d of %d (corrected bits %d)\n", vmatch, nref, verr);
    return vmatch == nref ? 0 : 3;
}
