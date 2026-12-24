/*
 * 0xD74 CAT commands for the TH-D74 (V1.11), added to the stock CAT table.
 *
 * Every build has ZV and ZR (read-only: the codeplug editor reads the codeplug with ZR, the installer the running
 * version). The others are development tools (screenshots, memory writes, keys, SD card) and are built only with
 * CAT_DEBUG=1 (make arm DEBUG=1, or CRASHLOG=1).
 *
 * The stock table (53 entries @0xC002A82C) is replaced by cat_table below: the same 53 entries plus
 * ours. The two dispatchers load its address from the table's old first word and compare against
 * CAT_N (patch words in the Makefile). Handlers run in the App task:
 * keep them short, no big stack buffers.
 *
 *   ZV                 -> "ZV EXT<version>" (release) / "ZV DBG<version>" (CAT_DEBUG)
 *   ZR aaaaaaaa,n      read n (hex, 1..100) bytes at hex address a -> "ZR <2n hex digits>"
 *   ZW aaaaaaaa,hh..   write bytes (hex pairs, up to 32) at a -> "ZW"
 *   ZS                 snapshot the 240x180 RGB565 framebuffer, then send
 *                        "ZS 00015180,<sum32 hex>\r" + 86400 raw bytes (little-endian pixels)
 *   ZT n               hex of snapshot bytes n*240 .. n*240+239 (n decimal 0..359; text-only fallback)
 *   ZK kk,s            key kk (hex) pressed (s=1) or released (s=0), like the physical key:
 *                        00 MODE 01 MENU 02 A/B 03 F 04 MONI 05 Up 06 Down 07 Left 08 Right 09 ENT
 *                        0A-13 digits 0-9, 14 * , 15 #, 16-18 mic PF1-3. PTT (19+) is refused:
 *                        transmit only via the stock TX/RX commands. Every press needs its release.
 *                        Long press: hold >= 1 s (0.5 s for Left/Right) before the release.
 *   ZL path            list a directory on the SD card: "ZL D name" / "ZL F size name" lines, then "ZL ." 
 *   ZI path            stat: "ZI D|F,size" ("ZI E,err" if missing)
 *   ZG path,off,n      read n (decimal, 1..200) bytes at off (decimal) -> "ZG <hex>" (fewer at EOF)
 *   ZA path,hexbytes   append bytes (file created if missing) -> "ZA <bytes written>"
 *   ZM path            mkdir -> "ZM" / "ZM E,err"
 *   ZX path            delete a file -> "ZX" / "ZX E,err"
 *   ZO path            fast upload: create/truncate and keep open -> "ZO"
 *   ZB off,hexbytes    fast upload: up to ~120 bytes (whole CAT line <= 256 chars, longer wedges the radio's USB CAT input) at byte offset off (must equal the bytes received so far),
 *                        buffered in RAM, written in 32 KB blocks -> "ZB <bytes so far>" / "ZB E,<expected off>"
 *   ZC                 fast upload: flush and close -> "ZC <file size>"
 *     (SD: "N" if the card is not mounted or is in USB mass-storage mode)
 *   ZD s,d,f,b         fake a received DMR call on the main screen (ui.c): src s, dst d (decimal),
 *                        flco f (0 group, 3 private), band b; "ZD E" = call ended
 *   ZE d,n             encoder dial: d=1 clockwise / 0 counter-clockwise, n steps (decimal 1..127)
 *
 * Errors: "?" bad format, "N" refused.
 */
#include <stdint.h>

typedef void (*cat_fn)(char *line, unsigned short len, unsigned char *st);
struct cat_ent { cat_fn fn; char nm[2]; unsigned short z; };

#define cat_reply ((void (*)(const char *, const void *, unsigned))0xc002c135u)  /* "NM data\r", data <= 520 */
#define cat_raw   ((void (*)(unsigned, const void *, unsigned))0xc002bf1fu)      /* raw bytes, port of this command */
#define cat_q     ((void (*)(void))0xc002bf69u)                                  /* "?\r" */
#define cat_n     ((void (*)(void))0xc002bf39u)                                  /* "N\r" */

#define FB        ((const uint8_t *)0xC22C7818u)   /* display task framebuffer, 240x180 RGB565, stride 480 */
#define FB_BYTES  (240u * 180u * 2u)
#define DBG_VERSION "5"
#ifndef CAT_DEBUG
#define CAT_DEBUG 0
#endif

#if CAT_DEBUG
static uint8_t snap[FB_BYTES];
static int snap_ok;
#endif
static char out[520];

static const char hx[] = "0123456789ABCDEF";

static int hexval(char c)
{
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    return -1;
}

/* parse hex digits from *p up to a non-hex char; returns digit count */
static int gethex(const char **p, const char *end, uint32_t *v)
{
    int n = 0, d;
    *v = 0;
    while (*p < end && (d = hexval(**p)) >= 0 && n < 8) { *v = *v << 4 | (uint32_t)d; (*p)++; n++; }
    return n;
}

#if CAT_DEBUG
static int getdec(const char **p, const char *end, uint32_t *v)
{
    int n = 0;
    *v = 0;
    while (*p < end && **p >= '0' && **p <= '9' && n < 9) { *v = *v * 10 + (uint32_t)(**p - '0'); (*p)++; n++; }
    return n;
}
#endif

static void hexdump_reply(const char *nm, const volatile uint8_t *a, unsigned n)
{
    unsigned i;
    for (i = 0; i < n; i++) { uint8_t b = a[i]; out[2 * i] = hx[b >> 4]; out[2 * i + 1] = hx[b & 15]; }
    cat_reply(nm, out, 2 * n);
}

#if CAT_DEBUG
#define KEY_POST  ((void (*)(uint32_t key, uint32_t release))0xc00c24c5u)   /* keypad matrix keys 00-15 */
#define MICPF_POST ((void (*)(uint32_t key, uint32_t press))0xc00c2505u)   /* mic PF keys 16-18 */
#define DIAL_POST ((void (*)(uint32_t dir, uint32_t n))0xc0031943u)        /* as stock UP/DW */

static void zk(char *l, unsigned short len, unsigned char *st)
{
    const char *p = l + 3, *end = l + len - 1;
    uint32_t k, s;
    *st = 2;
    if (len < 7 || l[2] != ' ' || gethex(&p, end, &k) != 2 || p >= end || *p++ != ',' || !getdec(&p, end, &s) || p != end || s > 1) { cat_q(); return; }
    if (k > 0x18) { cat_n(); return; }
    if (k <= 0x15) KEY_POST(k, !s); else MICPF_POST(k, s);
    cat_reply("ZK", 0, 0);
}

static void ze(char *l, unsigned short len, unsigned char *st)
{
    const char *p = l + 3, *end = l + len - 1;
    uint32_t d, n;
    *st = 2;
    if (len < 7 || l[2] != ' ' || !getdec(&p, end, &d) || p >= end || *p++ != ',' || !getdec(&p, end, &n) || p != end) { cat_q(); return; }
    if (d > 1 || n < 1 || n > 127) { cat_n(); return; }
    /* no DIAL_BUSY check: stock UP/DW refuse outside the main screen, but the dial must work in menus too */
    DIAL_POST(d, n);
    cat_reply("ZE", 0, 0);
}
#endif

static void zv(char *l, unsigned short len, unsigned char *st)
{
    (void)l; (void)len;
#if CAT_DEBUG
    cat_reply("ZV", "DBG" DBG_VERSION, 3 + sizeof DBG_VERSION - 1);
#else
    cat_reply("ZV", "EXT" DBG_VERSION, 3 + sizeof DBG_VERSION - 1);
#endif
    *st = 2;
}

static void zr(char *l, unsigned short len, unsigned char *st)
{
    const char *p = l + 3, *end = l + len - 1;     /* len includes '\r' */
    uint32_t a, n;
    *st = 2;
    if (len < 6 || l[2] != ' ' || !gethex(&p, end, &a) || p >= end || *p++ != ',' || !gethex(&p, end, &n) || p != end) { cat_q(); return; }
    if (n == 0 || n > 0x100 || 2 * n > sizeof out) { cat_n(); return; }
    hexdump_reply("ZR", (const volatile uint8_t *)a, n);
}

#if CAT_DEBUG
static void zw(char *l, unsigned short len, unsigned char *st)
{
    const char *p = l + 3, *end = l + len - 1;
    uint32_t a;
    uint8_t buf[32];
    unsigned n = 0, i;
    *st = 2;
    if (len < 6 || l[2] != ' ' || !gethex(&p, end, &a) || p >= end || *p++ != ',') { cat_q(); return; }
    while (p < end) {
        int h = hexval(p[0]), lo = p + 1 < end ? hexval(p[1]) : -1;
        if (h < 0 || lo < 0 || n >= sizeof buf) { cat_q(); return; }
        buf[n++] = (uint8_t)(h << 4 | lo); p += 2;
    }
    if (!n) { cat_q(); return; }
    for (i = 0; i < n; i++) ((volatile uint8_t *)a)[i] = buf[i];
    cat_reply("ZW", 0, 0);
}

static void take_snapshot(void)
{
    const uint32_t *s = (const uint32_t *)FB;
    uint32_t *d = (uint32_t *)snap, i;
    for (i = 0; i < FB_BYTES / 4; i++) d[i] = s[i];
    snap_ok = 1;
}

static void zs(char *l, unsigned short len, unsigned char *st)
{
    uint32_t sum = 0, i;
    char *p = out;
    (void)l;
    *st = 2;
    if (len != 3) { cat_q(); return; }
    take_snapshot();
    for (i = 0; i < FB_BYTES; i++) sum += snap[i];
    *p++ = 'Z'; *p++ = 'S'; *p++ = ' ';
    for (i = 0; i < 8; i++) *p++ = hx[(FB_BYTES >> (28 - 4 * i)) & 15];
    *p++ = ',';
    for (i = 0; i < 8; i++) *p++ = hx[(sum >> (28 - 4 * i)) & 15];
    *p++ = '\r';
    cat_raw(0x110, out, (unsigned)(p - out));
    for (i = 0; i < FB_BYTES; i += 2048)
        cat_raw(0x110, snap + i, FB_BYTES - i < 2048 ? FB_BYTES - i : 2048);
}

static void zt(char *l, unsigned short len, unsigned char *st)
{
    const char *p = l + 3, *end = l + len - 1;
    uint32_t n;
    *st = 2;
    if (len < 5 || l[2] != ' ' || !getdec(&p, end, &n) || p != end) { cat_q(); return; }
    if (n >= FB_BYTES / 240) { cat_n(); return; }
    if (n == 0 || !snap_ok) take_snapshot();      /* chunk 0 starts a new consistent snapshot */
    hexdump_reply("ZT", snap + n * 240, 240);
}

/* ui.c (linked into callerid.elf; symbols via --just-symbols) */
void ui_dmr(const volatile uint8_t *d);
void ui_end(void);

static void zd(char *l, unsigned short len, unsigned char *st)
{
    const char *p = l + 3, *end = l + len - 1;
    uint32_t v[4];
    static uint8_t pl[12];
    int i;
    *st = 2;
    if (len == 5 && l[2] == ' ' && l[3] == 'E') { ui_end(); cat_reply("ZD", 0, 0); return; }
    if (len < 10 || l[2] != ' ') { cat_q(); return; }
    for (i = 0; i < 4; i++) {
        if (!getdec(&p, end, &v[i]) || (i < 3 ? (p >= end || *p++ != ',') : p != end)) { cat_q(); return; }
    }
    pl[0] = (uint8_t)(v[0] >> 16); pl[1] = (uint8_t)(v[0] >> 8); pl[2] = (uint8_t)v[0];
    pl[3] = (uint8_t)(v[1] >> 16); pl[4] = (uint8_t)(v[1] >> 8); pl[5] = (uint8_t)v[1];
    pl[6] = (uint8_t)v[2]; pl[7] = (uint8_t)(v[3] & 1);
    ui_dmr(pl);
    cat_reply("ZD", 0, 0);
}


/* ---- SD card: the vendor FS layer's Unix-style calls, safe from other tasks for a short
   open..close; SD_POWER brackets every access as the stock Fs-task handlers do ---- */
#define FS_OPEN     ((int  (*)(const char *, int, int))        0xc00ba3e1u)
#define FS_CLOSE    ((int  (*)(int))                            0xc00ba437u)
#define FS_READ     ((int  (*)(int, void *, unsigned))          0xc00ba453u)
#define FS_WRITE    ((int  (*)(int, const void *, unsigned))    0xc00ba477u)
#define FS_LSEEK    ((int  (*)(int, int, int))                  0xc00ba49bu)
#define FS_MKDIR    ((int  (*)(const char *))                   0xc00ba4c1u)
#define FS_UNLINK   ((int  (*)(const char *))                   0xc00ba501u)
#define FS_STAT     ((int  (*)(const char *, void *))           0xc00ba591u)   /* mode u16 @0, size u32 @0xC */
#define FS_OPENDIR  ((void *(*)(const char *))                  0xc00ba605u)
#define FS_READDIR  ((char *(*)(void *))                        0xc00ba65fu)
#define FS_CLOSEDIR ((void (*)(void *))                         0xc00ba657u)
#define FS_ERRNO    ((int  (*)(void))                           0xc00ba927u)
#define SD_POWER    ((void (*)(int))                            0xc0080955u)   /* 1 = MMCSD1 clock on, 0 = off */
#define SD_STATE    (*(volatile uint8_t *)0xc235e005u)                         /* 2 = mounted, not USB mass storage */

static char path[96], path2[200];
static uint32_t stbuf[32];

/* copy "path" (until ',' or end of line) into path[]; returns pointer after it */
static const char *get_path(const char *p, const char *end, char *dst, unsigned max)
{
    unsigned n = 0;
    while (p < end && *p != ',' && n + 1 < max) dst[n++] = *p++;
    dst[n] = 0;
    return n ? p : 0;
}

static int sd_ok(void) { return SD_STATE == 2; }

static char *put_u(char *p, uint32_t v)
{
    char d[10]; int n = 0;
    do { d[n++] = (char)('0' + v % 10u); v /= 10u; } while (v);
    while (n) *p++ = d[--n];
    return p;
}
static void reply_err(const char *nm, int err)
{
    char b[16], *p = b;
    *p++ = 'E'; *p++ = ',';
    if (err < 0) { *p++ = '-'; err = -err; }
    p = put_u(p, (uint32_t)err);
    cat_reply(nm, b, (unsigned)(p - b));
}

static void zl(char *l, unsigned short len, unsigned char *st)
{
    const char *end = l + len - 1;
    void *d;
    char *nm;
    *st = 2;
    if (len < 5 || l[2] != ' ' || !get_path(l + 3, end, path, sizeof path)) { cat_q(); return; }
    if (!sd_ok()) { cat_n(); return; }
    SD_POWER(1);
    d = FS_OPENDIR(path);
    if (!d) { int e = FS_ERRNO(); SD_POWER(0); reply_err("ZL", e); return; }
    while ((nm = FS_READDIR(d)) != 0) {
        char *p = out;
        unsigned n = 0, pl = 0;
        int isdir = 0;
        uint32_t size = 0;
        if (nm[0] == '.' && (nm[1] == 0 || (nm[1] == '.' && nm[2] == 0))) continue;
        while (path[pl] && pl < sizeof path2 - 2) { path2[pl] = path[pl]; pl++; }
        if (pl && path2[pl - 1] != '/') path2[pl++] = '/';
        while (nm[n] && pl + 1 < sizeof path2) path2[pl++] = nm[n++];
        path2[pl] = 0;
        if (FS_STAT(path2, stbuf) == 0) {
            isdir = (stbuf[0] & 0x4000u) != 0;
            size = stbuf[3];
        }
        *p++ = 'Z'; *p++ = 'L'; *p++ = ' '; *p++ = isdir ? 'D' : 'F'; *p++ = ' ';
        if (!isdir) { p = put_u(p, size); *p++ = ' '; }
        for (n = 0; nm[n] && p < out + sizeof out - 2; n++) *p++ = nm[n];
        *p++ = '\r';
        cat_raw(0x110, out, (unsigned)(p - out));
    }
    FS_CLOSEDIR(d);
    SD_POWER(0);
    cat_reply("ZL", ".", 1);
}

static void zi(char *l, unsigned short len, unsigned char *st)
{
    const char *end = l + len - 1;
    char b[24], *p = b;
    *st = 2;
    if (len < 5 || l[2] != ' ' || !get_path(l + 3, end, path, sizeof path)) { cat_q(); return; }
    if (!sd_ok()) { cat_n(); return; }
    SD_POWER(1);
    if (FS_STAT(path, stbuf) != 0) { int e = FS_ERRNO(); SD_POWER(0); reply_err("ZI", e); return; }
    SD_POWER(0);
    *p++ = (stbuf[0] & 0x4000u) ? 'D' : 'F'; *p++ = ',';
    p = put_u(p, stbuf[3]);
    cat_reply("ZI", b, (unsigned)(p - b));
}

static void zg(char *l, unsigned short len, unsigned char *st)
{
    const char *end = l + len - 1, *p;
    uint32_t off, n;
    static uint8_t buf[200];
    int fd, r;
    *st = 2;
    if (len < 9 || l[2] != ' ' || !(p = get_path(l + 3, end, path, sizeof path)) || p >= end || *p++ != ','
        || !getdec(&p, end, &off) || p >= end || *p++ != ',' || !getdec(&p, end, &n) || p != end) { cat_q(); return; }
    if (n < 1 || n > sizeof buf) { cat_n(); return; }
    if (!sd_ok()) { cat_n(); return; }
    SD_POWER(1);
    fd = FS_OPEN(path, 0, 0);
    if (fd < 0) { int e = FS_ERRNO(); SD_POWER(0); reply_err("ZG", e); return; }
    r = FS_LSEEK(fd, (int)off, 0) < 0 ? -1 : FS_READ(fd, buf, n);
    if (r < 0) r = 0;
    FS_CLOSE(fd);
    SD_POWER(0);
    hexdump_reply("ZG", buf, (unsigned)r);
}

static void za(char *l, unsigned short len, unsigned char *st)
{
    const char *end = l + len - 1, *p;
    static uint8_t buf[64];
    unsigned n = 0;
    int fd, r;
    char b[12];
    *st = 2;
    if (len < 8 || l[2] != ' ' || !(p = get_path(l + 3, end, path, sizeof path)) || p >= end || *p++ != ',') { cat_q(); return; }
    while (p < end) {
        int h = hexval(p[0]), lo = p + 1 < end ? hexval(p[1]) : -1;
        if (h < 0 || lo < 0 || n >= sizeof buf) { cat_q(); return; }
        buf[n++] = (uint8_t)(h << 4 | lo); p += 2;
    }
    if (!n) { cat_q(); return; }
    if (!sd_ok()) { cat_n(); return; }
    SD_POWER(1);
    fd = FS_OPEN(path, 0x202, 0);                   /* RDWR | CREAT, as stock */
    if (fd < 0) { int e = FS_ERRNO(); SD_POWER(0); reply_err("ZA", e); return; }
    FS_LSEEK(fd, 0, 2);
    r = FS_WRITE(fd, buf, n);
    FS_CLOSE(fd);
    SD_POWER(0);
    if (r < 0) { reply_err("ZA", FS_ERRNO()); return; }
    cat_reply("ZA", b, (unsigned)(put_u(b, (uint32_t)r) - b));
}

static void zm_zx(char *l, unsigned short len, unsigned char *st, int del)
{
    const char *end = l + len - 1;
    const char *nm = del ? "ZX" : "ZM";
    int r;
    *st = 2;
    if (len < 5 || l[2] != ' ' || !get_path(l + 3, end, path, sizeof path)) { cat_q(); return; }
    if (!sd_ok()) { cat_n(); return; }
    SD_POWER(1);
    r = del ? FS_UNLINK(path) : FS_MKDIR(path);
    if (r != 0) r = FS_ERRNO();
    SD_POWER(0);
    if (r) reply_err(nm, r); else cat_reply(nm, 0, 0);
}
static void zm(char *l, unsigned short len, unsigned char *st) { zm_zx(l, len, st, 0); }
static void zx(char *l, unsigned short len, unsigned char *st) { zm_zx(l, len, st, 1); }

/* ---- fast upload: one open file, data collected in RAM and written in big blocks ---- */
#define UP_BUF 32768u
static uint8_t up_buf[UP_BUF];
static unsigned up_fill;
static uint32_t up_pos;
static int up_fd = -1, up_err;

static void up_flush(void)
{
    if (up_fd >= 0 && up_fill) {
        if (FS_WRITE(up_fd, up_buf, up_fill) != (int)up_fill) up_err = FS_ERRNO() ? FS_ERRNO() : -1;
    }
    up_fill = 0;
}
static void up_close(void)
{
    if (up_fd < 0) return;
    up_flush();
    FS_CLOSE(up_fd);
    up_fd = -1;
    SD_POWER(0);
}

static void zo(char *l, unsigned short len, unsigned char *st)
{
    const char *end = l + len - 1;
    *st = 2;
    if (len < 5 || l[2] != ' ' || !get_path(l + 3, end, path, sizeof path)) { cat_q(); return; }
    up_close();
    if (!sd_ok()) { cat_n(); return; }
    SD_POWER(1);
    up_fd = FS_OPEN(path, 0x602, 0);                  /* RDWR | CREAT | TRUNC */
    if (up_fd < 0) { int e = FS_ERRNO(); SD_POWER(0); reply_err("ZO", e); return; }
    up_fill = 0; up_pos = 0; up_err = 0;
    cat_reply("ZO", 0, 0);
}

static void zb(char *l, unsigned short len, unsigned char *st)
{
    const char *end = l + len - 1, *p = l + 3;
    uint32_t off;
    char b[16];
    *st = 2;
    if (len < 8 || l[2] != ' ' || !getdec(&p, end, &off) || p >= end || *p++ != ',') { cat_q(); return; }
    if (up_fd < 0 || up_err) { reply_err("ZB", up_err ? up_err : -1); return; }
    if (off != up_pos) { reply_err("ZB", (int)up_pos); return; }   /* lost / truncated line: resend from up_pos */
    if ((unsigned)(end - p) & 1u) { cat_q(); return; }
    {
        const char *q;
        for (q = p; q < end; q += 2) if (hexval(q[0]) < 0 || hexval(q[1]) < 0) { cat_q(); return; }
        for (q = p; q < end; q += 2) {
            up_buf[up_fill++] = (uint8_t)(hexval(q[0]) << 4 | hexval(q[1]));
            up_pos++;
            if (up_fill == UP_BUF) up_flush();
        }
    }
    if (up_err) { reply_err("ZB", up_err); return; }
    cat_reply("ZB", b, (unsigned)(put_u(b, up_pos) - b));
}

static void zc(char *l, unsigned short len, unsigned char *st)
{
    char b[16];
    (void)l; (void)len;
    *st = 2;
    if (up_fd < 0) { cat_n(); return; }
    up_close();
    if (up_err) { reply_err("ZC", up_err); return; }
    cat_reply("ZC", b, (unsigned)(put_u(b, up_pos) - b));
}

#endif   /* CAT_DEBUG */

/* 53 stock entries + ours; the Makefile patches the dispatchers' compare with the same count (CAT_N there) */
#define CAT_N (CAT_DEBUG ? 70 : 55)
__attribute__((used, aligned(4))) const struct cat_ent cat_table[CAT_N] = {
#include "cat_stock.h"
    { zv, { 'Z', 'V' }, 0 },
    { zr, { 'Z', 'R' }, 0 },
#if CAT_DEBUG
    { zw, { 'Z', 'W' }, 0 },
    { zs, { 'Z', 'S' }, 0 },
    { zt, { 'Z', 'T' }, 0 },
    { zk, { 'Z', 'K' }, 0 },
    { ze, { 'Z', 'E' }, 0 },
    { zd, { 'Z', 'D' }, 0 },
    { zl, { 'Z', 'L' }, 0 },
    { zi, { 'Z', 'I' }, 0 },
    { zg, { 'Z', 'G' }, 0 },
    { za, { 'Z', 'A' }, 0 },
    { zm, { 'Z', 'M' }, 0 },
    { zx, { 'Z', 'X' }, 0 },
    { zo, { 'Z', 'O' }, 0 },
    { zb, { 'Z', 'B' }, 0 },
    { zc, { 'Z', 'C' }, 0 },
#endif
};
