/* ysf_test in48k.wav [-i]: dmr_rx front end + ysf_rx with per-frame trace (build with -DYSF_TRACE) */
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include "../dmr_rx.h"
#include "../ysf_rx.h"
static dmr_rx_t fe; static ysf_rx_t ys;
static unsigned char ref[20000][49]; static int nref, vi, vmatch;
static void vcb(void *c, const char d[49], int e)
{
    (void)c; (void)e;
    if (nref) { if (!memcmp(d, ref[vi % nref], 49)) vmatch++; vi++; }
}
static void ccb(void *c, int k, const char *s, const char *d, int g)
{ (void)c; printf("CALL kind %d src '%.10s' dst '%.10s' dgid %d\n", k, s ? s : "", d ? d : "", g); }
int main(int argc, char **argv)
{
    FILE *in = fopen(argv[1], "rb"); char id[4]; unsigned sz; int16_t b[24]; float inv = argc > 2 ? -1 : 1;
    fseek(in, 12, SEEK_SET);
    for (;;) { if (fread(id, 1, 4, in) != 4 || fread(&sz, 4, 1, in) != 1) return 1; if (!memcmp(id, "data", 4)) break; fseek(in, sz, SEEK_CUR); }
    if (getenv("YSF_REF")) { FILE *r = fopen(getenv("YSF_REF"), "rb"); nref = (int)fread(ref, 49, 20000, r); fclose(r); }
    dmr_rx_init(&fe, 0, 0, 0); ysf_rx_init(&ys, &fe, vcb, ccb, 0);
    while (fread(b, 2, 24, in) == 24) {
        if (inv < 0) for (int i = 0; i < 24; i++) b[i] = (int16_t)-b[i];
        dmr_rx_process(&fe, b, 24); ysf_rx_block(&ys); ysf_rx_service(&ys);
    }
    printf("syncs %u fly %u fich ok %u bad %u hdr %u term %u vd2 %u csd ok %u bad %u vframes %u vch errs %u assumed %u | dmr syncs %u/%u\n",
           ys.n_sync, ys.n_fly, ys.n_fich_ok, ys.n_fich_bad, ys.n_hdr, ys.n_term, ys.n_vd2, ys.n_csd_ok, ys.n_csd_bad,
           ys.n_vframes, ys.n_vch_errs, ys.n_assumed, fe.n_sync_voice, fe.n_sync_data);
    if (nref) printf("voice frames bit-exact vs reference: %d of %d\n", vmatch, vi);
    return 0;
}
