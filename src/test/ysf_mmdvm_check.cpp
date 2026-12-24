// Decode frames written by ysf_tx_test (kind byte + 120-byte frame) with MMDVMHost's own YSF classes.
#include <cstdio>
#include <cstring>
#include "YSFFICH.h"
#include "YSFPayload.h"
#include "YSFDefines.h"
void Log(unsigned int, const char*, ...) {}
int main(int argc, char **argv)
{
    FILE *f = fopen(argv[1], "rb");
    unsigned char fr[121];
    int n = 0, bad = 0;
    CYSFPayload pl;
    while (fread(fr, 1, 121, f) == 121) {
        unsigned char *d = fr + 1;
        CYSFFICH fich;
        bool ok = fich.decode(d);
        if (memcmp(d, YSF_SYNC_BYTES, 5)) { printf("%2d: bad sync\n", n); bad++; }
        if (!ok) { printf("%2d: FICH CRC fail\n", n); bad++; n++; continue; }
        printf("%2d: kind %d FI %u CM %u BN %u BT %u FN %u FT %u DT %u MR %u DGID %u", n, fr[0], fich.getFI(),
               fich.getCM(), fich.getBN(), fich.getBT(), fich.getFN(), fich.getFT(), fich.getDT(), fich.getMR(), fich.getDGId());
        if (fich.getFI() == YSF_FI_HEADER || fich.getFI() == YSF_FI_TERMINATOR) {
            bool v = pl.processHeaderData(d);
            printf("  CSD1 %s", v ? "ok" : "FAIL");
            if (v) printf(" src '%.10s' dst '%.10s'", pl.getSource(), pl.getDest());
            if (!v) bad++;
        } else {
            bool v = pl.processVDMode2Data(d, fich.getFN());
            unsigned int e = pl.processVDMode2Audio(d);
            printf("  DCH %s  VCH triplet errors %u", v ? "ok" : "FAIL", e);
            if (fich.getFN() <= 1 && !v) bad++;
            if (e) bad++;
        }
        printf("\n");
        n++;
    }
    printf("%d frames, %d problems -> %s\n", n, bad, bad ? "FAIL" : "PASS");
    return bad != 0;
}
