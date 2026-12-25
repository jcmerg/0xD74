/* The name databases (src/arm/sdlook.c lookups) on a stand-in SD card, made by tools/dmrdb.py: ./names_sd_test DIR -> PASS */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#define SDLOOK_HOST_TEST
static const char *dir; static FILE *fp; static int sd = 2, opens;
static int fs_open(const char *p, int fl, int m) { char n[300]; (void)fl; (void)m; opens++;
    if (strncmp(p, "/KENWOOD/TH-D74/0XD74/", 22)) return -1;
    snprintf(n, sizeof n, "%s/%s", dir, p + 22); fp = fopen(n, "rb"); return fp ? 3 : -1; }
static int fs_close(int fd) { (void)fd; fclose(fp); fp = 0; return 0; }
static int fs_read(int fd, void *b, unsigned n) { (void)fd; return (int)fread(b, 1, n, fp); }
static int fs_lseek(int fd, int o, int w) { (void)fd; return fseek(fp, o, w) ? -1 : (int)ftell(fp); }
#define FS_OPEN fs_open
#define FS_CLOSE fs_close
#define FS_READ fs_read
#define FS_WRITE(f, b, n) ((int)(n))
#define FS_LSEEK fs_lseek
#define FS_MKDIR(p) ((void)(p))
#define SD_POWER(x) ((void)(x))
#define SD_STATE sd
#define FS_DISPATCH(m) ((void)(m))
#define TASK_ID() 0x10
#define MBOX_OF(x) (x)
#define MSG_POOL(x) (x)
static void *sent;
static void *msg_get(unsigned p, unsigned n, int spare) { (void)p; (void)n; (void)spare; return calloc(1, 512); }
static int msg_put(unsigned d, void *q) { (void)d; sent = q; return 1; }
#include "../arm/sdlook.c"
const char *rubric_cache(int r) { (void)r; return ""; }
int rubric_cache_put(int r, const char *n, int file) { (void)r; (void)n; (void)file; return 0; }
static uint32_t told[3];
void ui_dmr_name(uint32_t i, const char *c, const char *n) { (void)c; (void)n; told[0] = i; }
void ui_tg_name(uint32_t i, const char *n) { (void)n; told[1] = i; }
void ui_nxdn_name(uint32_t i) { told[2] = i; }
static int fails;
#define CHECK(c) do { if (!(c)) { fails++; printf("FAIL line %d: %s\n", __LINE__, #c); } } while (0)
static int answer(void) { void *m = sent; sent = 0; if (!m) return 0; fs_hook(m); free(m); return 1; }
int main(int argc, char **argv)
{
    const char *c = 0, *n = 0;
    dir = argc > 1 ? argv[1] : ".";
    CHECK(!sd_nxdn_lookup(1027, &c, &n) && answer() && told[2] == 1027 && !told[0] && !told[1]);
    CHECK(!sent && sd_nxdn_lookup(1027, &c, &n) && !strcmp(c, "N0NXDN") && !strcmp(n, "Kim"));
    CHECK(!sd_dmr_lookup(1027, &c, &n) && answer() && told[0] == 1027);          /* same number, the DMR list */
    CHECK(sd_dmr_lookup(1027, &c, &n) && !strcmp(c, "N0DMR") && !strcmp(n, "A name of 12"));
    CHECK(!sd_tg_lookup(1027, &n) && answer() && told[1] == 1027 && sd_tg_lookup(1027, &n) && !strcmp(n, "A talkgroup"));
    CHECK(sd_nxdn_lookup(1027, &c, &n) && !strcmp(c, "N0NXDN"));
    CHECK(!sd_nxdn_lookup(65535, 0, 0) && answer() && told[2] == 65535 && sd_nxdn_lookup(65535, &c, &n) && !strcmp(c, "N9LAST"));
    CHECK(!sd_nxdn_lookup(5, &c, &n) && answer() && told[2] == 65535);           /* not in the list: nobody is told ... */
    CHECK(!sd_nxdn_lookup(5, &c, &n) && !sent);                                  /* ... and it is not asked again */
    { lookup_msg_t *q = msg_new(EV_LOOKUP, 8); opens = 0; q->id = 1; q->kind = 3; fs_hook(q); free(q); CHECK(!opens); }
    dir = "/nonexistent"; CHECK(!sd_nxdn_lookup(6, &c, &n) && answer() && !sd_nxdn_lookup(6, &c, &n) && sent); answer();
    sd = 0; CHECK(!sd_nxdn_lookup(7, &c, &n) && !sent);
    puts(fails ? "FAIL" : "PASS");
    return fails != 0;
}
