// Decodes frames written by nxdn_tx_test (kind byte + 48 bytes) with MMDVMHost's own NXDN classes,
// following CNXDNControl::writeModem/processVoice (RF side): scrambler, LICH, SACCH (RAN, superframe
// VCALL), FACCH1 (VCALL / TX_REL), audio. Voice parameters are compared with the test's sequence.
//   nxdn_mmdvm_check frames.bin
#include <cstdio>
#include <cstring>
#include <cstdint>
#include <initializer_list>
#include "NXDNDefines.h"
#include "NXDNLICH.h"
#include "NXDNSACCH.h"
#include "NXDNFACCH1.h"
#include "NXDNLayer3.h"
#include "NXDNAudio.h"

static const unsigned char SCRAMBLER[] = {
	0x00U, 0x00U, 0x00U, 0x82U, 0xA0U, 0x88U, 0x8AU, 0x00U, 0xA2U, 0xA8U, 0x82U, 0x8AU, 0x82U, 0x02U,
	0x20U, 0x08U, 0x8AU, 0x20U, 0xAAU, 0xA2U, 0x82U, 0x08U, 0x22U, 0x8AU, 0xAAU, 0x08U, 0x28U, 0x88U,
	0x28U, 0x28U, 0x00U, 0x0AU, 0x02U, 0x82U, 0x20U, 0x28U, 0x82U, 0x2AU, 0xAAU, 0x20U, 0x22U, 0x80U,
	0xA8U, 0x8AU, 0x08U, 0xA0U, 0xAAU, 0x02U };

static uint32_t seed = 12345;
static int rnd() { seed = seed * 1103515245u + 12345u; return (int)((seed >> 16) & 1); }

int main(int argc, char** argv)
{
	if (argc < 2) { fprintf(stderr, "usage: nxdn_mmdvm_check frames.bin\n"); return 2; }
	FILE* f = fopen(argv[1], "rb");
	if (!f) return 2;
	unsigned char rec[49];
	int n = 0, fails = 0, vframes = 0, vok = 0, mask = 0;
	CNXDNLayer3 sf;
	while (fread(rec, 1, 49, f) == 49) {
		int kind = rec[0];
		unsigned char* data = rec + 1;
		if (data[0] != 0xCD || data[1] != 0xF5 || (data[2] & 0xF0) != 0x90) { printf("frame %d: bad FSW\n", n); fails++; }
		for (int i = 0; i < 48; i++) data[i] ^= SCRAMBLER[i];
		CNXDNLICH lich;
		bool lv = lich.decode(data);
		CNXDNSACCH sacch;
		bool sv = sacch.decode(data);
		printf("frame %2d kind %d: LICH %s raw %02X rfct %u fct %u opt %u dir %u | SACCH %s RAN %u struct %u",
		       n, kind, lv ? "ok" : "BAD", lich.getRaw(), lich.getRFCT(), lich.getFCT(), lich.getOption(), lich.getDirection(),
		       sv ? "ok" : "BAD", sacch.getRAN(), sacch.getStructure());
		if (!lv || !sv || sacch.getRAN() != 1 || lich.getDirection() != NXDN_LICH_DIRECTION_INBOUND) fails++;
		if (lich.getFCT() == NXDN_LICH_USC_SACCH_NS) {
			for (unsigned ofs : { NXDN_FSW_LENGTH_BITS + NXDN_LICH_LENGTH_BITS + NXDN_SACCH_LENGTH_BITS,
			                      NXDN_FSW_LENGTH_BITS + NXDN_LICH_LENGTH_BITS + NXDN_SACCH_LENGTH_BITS + NXDN_FACCH1_LENGTH_BITS }) {
				CNXDNFACCH1 facch;
				bool fv = facch.decode(data, ofs);
				unsigned char buf[10];
				facch.getData(buf);
				CNXDNLayer3 l3;
				l3.decode(buf, NXDN_FACCH1_LENGTH_BITS);
				printf(" | FACCH %s type %02X src %u dst %u grp %d", fv ? "ok" : "BAD", l3.getMessageType(),
				       l3.getSourceUnitId(), l3.getDestinationGroupId(), l3.getIsGroup());
				if (!fv || l3.getSourceUnitId() != 12345 || l3.getDestinationGroupId() != 202 || !l3.getIsGroup() ||
				    l3.getMessageType() != (kind == 2 ? NXDN_MESSAGE_TYPE_VCALL : NXDN_MESSAGE_TYPE_TX_REL)) fails++;
			}
		} else {
			unsigned char msg[3];
			sacch.getData(msg);
			switch (sacch.getStructure()) {
			case NXDN_SR_1_4: sf.decode(msg, 18U, 0U); mask = 1; break;
			case NXDN_SR_2_4: sf.decode(msg, 18U, 18U); mask |= 2; break;
			case NXDN_SR_3_4: sf.decode(msg, 18U, 36U); mask |= 4; break;
			case NXDN_SR_4_4: sf.decode(msg, 18U, 54U); mask |= 8; break;
			}
			if (mask == 0xF) {
				printf(" | superframe VCALL type %02X src %u dst %u grp %d", sf.getMessageType(), sf.getSourceUnitId(),
				       sf.getDestinationGroupId(), sf.getIsGroup());
				if (sf.getMessageType() != NXDN_MESSAGE_TYPE_VCALL || sf.getSourceUnitId() != 12345 || sf.getDestinationGroupId() != 202) fails++;
				mask = 0;
			}
			// audio: 2 x CNXDNAudio::decode (each 18 bytes -> 2 x 49 bits)
			for (int half = 0; half < 2; half++) {
				unsigned char out[14];
				memset(out, 0, sizeof out);
				CNXDNAudio audio;
				audio.decode(data + NXDN_FSW_LICH_SACCH_LENGTH_BYTES + 18 * half, out);
				for (int v = 0; v < 2; v++) {
					int same = 1;
					for (int i = 0; i < 49; i++) {
						int b = (out[(49 * v + i) >> 3] >> (7 - ((49 * v + i) & 7))) & 1;
						if (b != rnd()) same = 0;
					}
					vframes++; vok += same;
				}
			}
		}
		printf("\n");
		n++;
	}
	printf("%d frames, voice %d of %d parameter frames match\n", n, vok, vframes);
	if (vok != vframes) fails++;
	printf(fails ? "FAILED (%d)\n" : "PASS\n", fails);
	return fails != 0;
}
