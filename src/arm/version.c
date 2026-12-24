/* Firmware version shown on the radio.
 *
 * Stock c006a72c(dst) copies the 16-byte header string at 0xC00000A0 ("V1.11.000"), then puts 5 chars ("V1.11")
 * into dst and returns 1 when the last three digits are "000", else 9 chars and 0. Its callers are display paths
 * (version widget c006a894, menu getter c01301e2, c013bf8e). The Makefile replaces its first 8 bytes with a jump
 * here. CAT FV (c002b0b8) reads the header itself and keeps reporting V1.11, which PC programming software checks.
 */
#ifndef D74_VERSION
#error "D74_VERSION comes from the Makefile (VERSION, up to 9 characters: the stock getter allows \"V1.11.000\")"
#endif

int fw_version(char *dst)
{
    static const char v[] = D74_VERSION;
    unsigned i;
    for (i = 0; i < sizeof v - 1 && i < 9; i++) dst[i] = v[i];
    return 1;
}

/* The firmware header's version field (0xC00000A0, 15 chars: what the bootloader's programming-mode screen shows as
 * "Current Version", and what the update protocol compares) is set to the same VERSION by the Makefile. Its other
 * readers keep the stock string: c0027a50(dst, len) = memcpy(dst, 0xC00000A0, len) is called by CAT FV (c002b0d2,
 * PC programming software checks it) and by c00b6200 (5 chars into a status record); those two BLs come here. */
void stock_version(char *dst, unsigned len)
{
    static const char v[16] = "V1.11.000      ";
    unsigned i;
    for (i = 0; i < len && i < sizeof v; i++) dst[i] = v[i];
    for (; i < len; i++) dst[i] = 0;
}
