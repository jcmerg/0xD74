// Decode dmr_tx bursts with G4KLX MMDVMHost's own DMR classes (ref/MMDVMHost):
//   mmdvm_check bursts.bin     (records: kind byte + 33-byte burst, from dmr_tx_test)
// Checks sync, slot type, CSBK (BS_Dwn_Act), full LC, EMB, embedded LC and AMBE FEC
// exactly as the hotspot software will.
#include <cstdio>
#include <cstdarg>
#include <cstring>
#include "DMRSlotType.h"
#include "DMREMB.h"
#include "DMREmbeddedData.h"
#include "DMRFullLC.h"
#include "DMRCSBK.h"
#include "DMRLC.h"
#include "AMBEFEC.h"
#include "DMRDefines.h"

void Log(unsigned int, const char* fmt, ...) { va_list a; va_start(a, fmt); vfprintf(stderr, fmt, a); va_end(a); fputc('\n', stderr); }

static unsigned long long sync48(const unsigned char* b)
{
	unsigned long long v = 0;
	for (int i = 108; i < 156; i++) v = (v << 1) | ((b[i >> 3] >> (7 - (i & 7))) & 1);
	return v;
}

int main(int argc, char** argv)
{
	FILE* f = fopen(argv[1], "rb");
	if (!f) return 1;
	unsigned char rec[34];
	int n = 0, bad = 0, csbk = 0, hdr = 0, term = 0, voice = 0, emblc = 0, ambeerr = 0, embbad = 0;
	CDMREmbeddedData ed;
	while (fread(rec, 1, 34, f) == 34) {
		unsigned char* b = rec + 1;
		unsigned long long s = sync48(b);
		n++;
		if (s == 0xD5D7F77FD757ULL) {
			CDMRSlotType st;
			st.putData(b);
			unsigned char dt = st.getDataType();
			if (st.getColorCode() != 1) { printf("burst %d: CC %u\n", n, st.getColorCode()); bad++; }
			if (dt == DT_CSBK) {
				CDMRCSBK c;
				if (!c.put(b) || c.getCSBKO() != CSBKO::BSDWNACT) { printf("burst %d: CSBK invalid\n", n); bad++; }
				else if (csbk++ == 0) printf("CSBK BS_Dwn_Act: src %u bsId %u\n", c.getSrcId(), c.getBSId());
			} else if (dt == DT_VOICE_LC_HEADER || dt == DT_TERMINATOR_WITH_LC) {
				CDMRFullLC fl;
				CDMRLC* lc = fl.decode(b, dt);
				if (!lc) { printf("burst %d: full LC (dt %u) invalid\n", n, dt); bad++; }
				else {
					if ((dt == DT_VOICE_LC_HEADER ? hdr : term) == 0)
						printf("%s: FLCO %d src %u dst %u\n", dt == DT_VOICE_LC_HEADER ? "Voice LC header" : "Terminator with LC",
						       int(lc->getFLCO()), lc->getSrcId(), lc->getDstId());
					(dt == DT_VOICE_LC_HEADER ? hdr : term)++;
					delete lc;
				}
			} else { printf("burst %d: unexpected data type %u\n", n, dt); bad++; }
		} else {
			bool sync = s == 0x7F7D5DD57DFDULL;
			unsigned char copy[33];
			memcpy(copy, b, 33);
			CAMBEFEC fec;
			ambeerr += fec.regenerateDMR(copy);
			voice++;
			if (!sync) {
				CDMREMB emb;
				emb.putData(b);
				if (emb.getColorCode() != 1 || emb.getPI()) { printf("burst %d: EMB CC %u PI %d\n", n, emb.getColorCode(), emb.getPI()); embbad++; }
				if (ed.addData(b, emb.getLCSS())) {
					CDMRLC* lc = ed.getLC();
					if (lc) {
						if (emblc++ == 0) printf("embedded LC: FLCO %d src %u dst %u\n", int(lc->getFLCO()), lc->getSrcId(), lc->getDstId());
						delete lc;
					}
				}
			}
		}
	}
	printf("%d bursts: CSBK %d, LC headers %d, terminators %d, voice %d (AMBE FEC bit errors %d), embedded LCs %d, EMB bad %d, other errors %d\n",
	       n, csbk, hdr, term, voice, ambeerr, emblc, embbad, bad);
	bool ok = bad == 0 && embbad == 0 && ambeerr == 0 && csbk && hdr && term && emblc > 0;
	printf(ok ? "PASS\n" : "FAIL\n");
	return ok ? 0 : 1;
}
