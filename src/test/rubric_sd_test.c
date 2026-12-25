/* RUBRICS.TXT (src/arm/sdlook.c) on a stand-in SD card: errors and card changes lose no names. ./rubric_sd_test -> PASS */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#define SDLOOK_HOST_TEST
static char file[2][4096]; static int size[2] = { -1, -1 }, card, pos, sd = 2;   /* size -1: no such file */
static int f_open, f_read = -1, f_write = -1, writes;             /* failures: open n times, the n-th read / write */
static int fs_open(const char *p, int fl, int m) { (void)p; (void)m; if (f_open) { f_open--; return -1; }
    if (size[card] < 0) { if (!(fl & 0x200)) return -1; size[card] = 0; } pos = 0; return 3; }
static int fs_read(int fd, void *b, unsigned n) { int k = size[card] - pos; (void)fd; if (f_read >= 0 && f_read-- == 0) return -1;
    if (k > (int)n) k = (int)n; memcpy(b, file[card] + pos, (size_t)k); pos += k; return k; }
static int fs_write(int fd, const void *b, unsigned n) { (void)fd; if (f_write >= 0 && f_write-- == 0) return -1;
    writes++; memcpy(file[card] + pos, b, n); pos += (int)n; if (pos > size[card]) size[card] = pos; return (int)n; }
static int fs_lseek(int fd, int o, int w) { (void)fd; return pos = w == 2 ? size[card] + o : o; }
static void *sent;
static int alloc_(void **q) { *q = calloc(1, 512); return 0; }
#define FS_OPEN fs_open
static int f_close; static int fs_close(int fd) { (void)fd; if (f_close) { f_close--; return -1; } return 0; }
#define FS_CLOSE fs_close
#define FS_READ fs_read
#define FS_WRITE fs_write
#define FS_LSEEK fs_lseek
#define FS_MKDIR(p) ((void)(p))
#define SD_POWER(x) ((void)(x))
#define SD_STATE sd
#define FS_DISPATCH(m) ((void)(m))
#define TASK_ID() 0x10
#define MBOX_OF(x) (x)
#define MSG_POOL(x) (x)
static void *msg_get(unsigned p, unsigned n, int spare) { void *q = 0; (void)p; (void)n; (void)spare; alloc_(&q); return q == (void *)-1 ? 0 : q; }
static int msg_put(unsigned d, void *q) { (void)d; sent = q; return 1; }
#include "../arm/sdlook.c"
static char names[96][18];
const char *rubric_cache(int r) { return names[r]; }
static char heard[96];
int rubric_cache_put(int r, const char *n, int file) { int c = 0; if (!file || !heard[r]) { c = memcmp(names[r], n, 18) != 0; memcpy(names[r], n, 18); }
    if (!file) heard[r] = 1; return c; }
void ui_dmr_name(uint32_t i, const char *c, const char *n) { (void)i; (void)c; (void)n; }
void ui_tg_name(uint32_t i, const char *n) { (void)i; (void)n; }
void ui_nxdn_name(uint32_t i) { (void)i; }
static int fails;
#define CHECK(c) do { if (!(c)) { fails++; printf("FAIL line %d: %s\n", __LINE__, #c); } } while (0)
static void run(int n) { while (n--) { sd_rubric_tick(); if (sent) { void *m = sent; sent = 0; fs_hook(m); free(m); } } }
static void learn(int r, const char *n) { char t[18] = { 0 }; strncpy(t, n, 17); sd_rubric_heard(rubric_cache_put(r, t, 0)); }
static void reboot(void) { memset(heard, 0, sizeof heard); memset(names, 0, sizeof names); rb_state = rb_dirty = rb_fails = 0; f_open = 0; f_read = f_write = -1; }
#define HAS(r, n) (!strcmp(names[r], n))
int main(void)
{
    int r, w; char t[18];
    run(5000); CHECK(size[0] == -1);                             /* nothing heard: no file */
    reboot(); learn(1, "Wetter"); run(2); CHECK(size[0] == 95 * 22);   /* first use: written at once, no waiting */
    learn(2, "x"); CHECK(sent != 0); run(1); CHECK(!memcmp(file[0] + 22, "02 x ", 5)); size[0] = -1; reboot(); w = writes;
    learn(1, "Wetter"); learn(95, "Seventeen chars 7"); run(5000);
    CHECK(size[0] == 95 * 22 && !memcmp(file[0], "01 Wetter           \r\n", 22));
    CHECK(writes - w <= 11 + 1);                                 /* a new file: 11 blocks of 9 lines, a later name: 1 */
    w = writes; learn(40, "Vierzig"); run(5000); CHECK(writes == w + 1); learn(40, ""); memset(names[40], 0, 18);
    size[0] = -1; run(5000); learn(1, "Wetter"); run(5000);
    w = writes; run(5000); CHECK(writes == w);                   /* unchanged: not written again */
    reboot(); run(5000); CHECK(HAS(1, "Wetter") && HAS(95, "Seventeen chars 7") && !names[2][0]);
    for (r = 2; r < 95; r++) { sprintf(t, "Name %d", r); learn(r, t); } run(5000);
    /* the first opens / reads after power-on fail, a name is heard: the others survive */
    reboot(); f_open = 2; learn(7, "Neu"); run(5000); CHECK(HAS(7, "Neu") && HAS(50, "Name 50"));
    reboot(); f_open = 5; learn(8, "Neu8"); run(9000); reboot(); run(5000); CHECK(HAS(8, "Neu8") && HAS(50, "Name 50") && HAS(1, "Wetter"));
    reboot(); f_read = 3; run(5000); CHECK(HAS(50, "Name 50"));
    /* a damaged line costs only itself */
    file[0][4 * 22] = 'x'; reboot(); run(5000); CHECK(!names[5][0] && HAS(6, "Name 6") && HAS(94, "Name 94"));
    learn(5, "Name 5"); run(5000); reboot(); run(5000); CHECK(HAS(5, "Name 5"));
    /* a failed save is repeated, a dead card is left alone after a few tries */
    learn(9, "Neu9"); f_write = 0; run(5000); reboot(); run(5000); CHECK(HAS(9, "Neu9") && HAS(50, "Name 50"));
    learn(9, "Neu9b"); f_open = 1000; run(100000); CHECK(f_open >= 1000 - 5 && f_open < 1000); f_open = 0;
    learn(9, "Neu9c"); run(5000); CHECK(!memcmp(file[0] + 8 * 22, "09 Neu9c ", 9));
    learn(9, "Neu9e"); f_close = 1; w = writes; run(1); CHECK(rb_dirty && rb_fails == 1); run(5000); CHECK(!rb_dirty && !rb_fails);
    /* the card recovers, only the same names are heard again */
    learn(9, "Neu9d"); f_open = 1000; run(100000); f_open = 0; run(5000); CHECK(memcmp(file[0] + 8 * 22, "09 Neu9d ", 9));
    learn(9, "Neu9d"); run(5000); CHECK(!memcmp(file[0] + 8 * 22, "09 Neu9d ", 9));
    /* saved by an editor: no spaces at the line ends, LF only, a longer line; nothing is lost, the layout comes back */
    { char e[4096]; int n = 0, i; reboot(); run(10); for (i = 1; i <= 95; i++) n += sprintf(e + n, "%02d %s\n", i, names[i]);
      memcpy(file[0], e, (size_t)n); size[0] = n; reboot(); run(5000);
      CHECK(HAS(1, "Wetter") && HAS(9, "Neu9d") && HAS(50, "Name 50") && HAS(95, "Seventeen chars 7") && size[0] == 95 * 22);
      n = 0; for (i = 1; i <= 95; i++) n += sprintf(e + n, "%02d %-24s\r\n", i, names[i]);
      memcpy(file[0], e, (size_t)n); size[0] = n; reboot(); run(5000); learn(50, "Fuenfzig"); run(5000); reboot(); run(5000);
      CHECK(HAS(1, "Wetter") && HAS(50, "Fuenfzig") && HAS(94, "Name 94") && HAS(95, "Seventeen chars 7"));
      w = writes; reboot(); run(5000); CHECK(writes == w); size[0] = 95 * 22; }
    /* another card with other names, then an empty one */
    memcpy(file[1], file[0], 95 * 22); size[1] = 95 * 22; memcpy(file[1] + 22, "02 Karte B          \r\n", 22);
    reboot(); run(10); CHECK(HAS(2, "Name 2")); learn(4, "Vier"); run(10);   /* 2 only from card A, 4 heard */
    sd = 0; run(10); card = 1; sd = 2; run(5000); CHECK(HAS(2, "Karte B")); learn(3, "Drei"); run(5000);
    CHECK(!memcmp(file[1] + 22, "02 Karte B ", 11) && !memcmp(file[1] + 44, "03 Drei ", 8) && !memcmp(file[1] + 66, "04 Vier ", 8));
    sd = 0; run(10); size[1] = -1; sd = 2; run(9000); CHECK(size[1] == 95 * 22 && !memcmp(file[1] + 44, "03 Drei ", 8));
    printf(fails ? "FAILED (%d)\n" : "PASS\n", fails);
    return fails != 0;
}
