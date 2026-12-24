/* frames.bin (dmr_pkt.py records: burst, frame, 96 x 0/1 in the receivers' [4][24] order)
 * -> 49-byte records of decoded AMBE+2 parameter bits (one per char, MSB first),
 * used as voice payload for synthetic YSF/NXDN test signals (tools/ysf_gen.py).
 *   ambe_params frames.bin params.bin */
#include <stdio.h>
#include "ambe_xo.h"

int main(int argc, char **argv)
{
    FILE *in, *out;
    unsigned char rec[98];
    char fr[4][24], d[49];
    int n = 0, bad = 0, i;
    if (argc < 3) { fprintf(stderr, "usage: ambe_params frames.bin params.bin\n"); return 1; }
    in = fopen(argv[1], "rb"); out = fopen(argv[2], "wb");
    if (!in || !out) return 1;
    while (fread(rec, 1, 98, in) == 98) {
        int e;
        for (i = 0; i < 96; i++) ((char *)fr)[i] = (char)rec[2 + i];
        e = ambe_xo_bits(fr, d);
        if (e > 3) bad++;
        fwrite(d, 1, 49, out);
        n++;
    }
    printf("%d frames (%d with > 3 corrected bits)\n", n, bad);
    return 0;
}
