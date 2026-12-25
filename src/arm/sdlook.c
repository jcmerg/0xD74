/*
 * SD card services for the DMR/YSF UI:
 * all in /KENWOOD/TH-D74/0XD74 (until 12/2026 /KENWOOD/TH-D74/DMR: the databases are still found there):
 *  - DMR ID -> callsign / first name   USERS.DB       (tools/dmrdb.py)
 *  - talkgroup -> name                  TGS.DB         (tools/dmrdb.py --tg)
 *  - NXDN ID -> callsign / first name   NXDN.DB        (tools/dmrdb.py --nxdn)
 *  - last-heard log (CSV, appended)     LASTHEARD.CSV
 *  - received pager messages (CSV)      PAGES.CSV
 *  - DAPNET rubric names (text)       RUBRICS.TXT
 *  - crash log (text, CRASHLOG builds)  CRASH.LOG
 *
 * Databases: 16-byte header (magic "DMRU" / "DMRT" / "DMRN", u32 count, u32 record size 24, u32 0), then records sorted by
 * id: u32 id + 20 bytes of text (USERS, NXDN: call[8] name[12]; TGS: name[20]), ASCII, space padded.
 *
 * The callers run in the DSP-message task (caller ID) and the UI task (UR line); only the Fs task (0x12) touches
 * the card in stock firmware, so every job is a message to it: our hook on its dispatcher call (bl @ 0xC01644B8 ->
 * fs_hook) handles events 0x01208001 (lookup {u32 id, u32 kind}) and 0x01208002 (append {text}); all other events
 * go to the stock dispatcher 0xc007fef0. Lookup results (found or not) are cached.
 */
#include <stdint.h>

#ifndef SDLOOK_HOST_TEST                                  /* src/test/rubric_sd_test.c brings its own */
#define FS_OPEN     ((int  (*)(const char *, int, int))        0xc00ba3e1u)
#define FS_CLOSE    ((int  (*)(int))                            0xc00ba437u)
#define FS_READ     ((int  (*)(int, void *, unsigned))          0xc00ba453u)
#define FS_WRITE    ((int  (*)(int, const void *, unsigned))    0xc00ba477u)
#define FS_LSEEK    ((int  (*)(int, int, int))                  0xc00ba49bu)
#define FS_MKDIR    ((int  (*)(const char *))                   0xc00ba4c1u)
#define SD_POWER    ((void (*)(int))                            0xc0080955u)   /* MMCSD1 clock on/off bracket */
#define SD_STATE    (*(volatile uint8_t *)0xc235e005u)                         /* 2 = mounted, not USB mass storage */

#define FS_DISPATCH ((void (*)(void *))0xc007fef1u)                            /* stock Fs-task dispatcher */
#define TASK_ID     ((uint32_t (*)(void))0xc001d6a3u)
#define MBOX_OF     ((uint32_t (*)(uint32_t))0xc001d5c1u)                     /* task/address -> mailbox (low byte) */
#define MSG_POOL    ((uint32_t (*)(uint32_t))0xc001d5fdu)
void *msg_get(uint32_t pool, uint32_t size, int spare);                       /* walk.c: never waits, 0 = no room */
int msg_put(uint32_t dest, void *b);                                          /* 1 = sent */
#endif
#define FS_TASK     0x12u
#define EV_LOOKUP   0x01208001u
#define EV_APPEND   0x01208002u
#define EV_APPEND_PG 0x01208003u
#define EV_APPEND_CR 0x01208004u
#define EV_RB_LOAD  0x01208005u
#define EV_RB_SAVE  0x01208006u

static const char dir_path[] = "/KENWOOD/TH-D74/0XD74";
enum { DB_DMR, DB_TG, DB_NXDN, DB_N };                   /* lookup kinds */
static const char *const db_path[DB_N] = { "/KENWOOD/TH-D74/0XD74/USERS.DB", "/KENWOOD/TH-D74/0XD74/TGS.DB", "/KENWOOD/TH-D74/0XD74/NXDN.DB" };
static const char *const db_old[2] = { "/KENWOOD/TH-D74/DMR/USERS.DB", "/KENWOOD/TH-D74/DMR/TGS.DB" };   /* before 12/2026 */
static const char db_magic[DB_N] = { 'U', 'T', 'N' };
static const char log_path[] = "/KENWOOD/TH-D74/0XD74/LASTHEARD.CSV";
static const char log_head[] = "time,mode,freq_mhz,src_id,callsign,name,dst_type,dst,seconds\r\n";
static const char pg_path[] = "/KENWOOD/TH-D74/0XD74/PAGES.CSV";
static const char pg_head[] = "time,band,freq_mhz,bit_rate,ric,function,type,errors,text\r\n";
static const char cr_path[] = "/KENWOOD/TH-D74/0XD74/CRASH.LOG";
static const char cr_head[] = "0xD74 crash log: the DSP's record of the run before each boot (make CRASHLOG=1)\r\n";

static const char rb_path[] = "/KENWOOD/TH-D74/0XD74/RUBRICS.TXT";

typedef struct { uint16_t src, dst; uint32_t ev; uint16_t rsv, len; } msg_hdr_t;
typedef struct { msg_hdr_t h; uint32_t id, kind; } lookup_msg_t;
#define APPEND_MAX 200
typedef struct { msg_hdr_t h; char text[APPEND_MAX]; } append_msg_t;

/* result cache (written by the Fs task, read by the requesting tasks) */
#define NCACHE 24
typedef struct { uint32_t id; uint8_t kind, state; char a[9], b[21]; } entry_t;   /* state 1 found, 2 not found */
static entry_t cache[NCACHE];
static unsigned cache_next;
static uint32_t pending_id[DB_N];

void ui_dmr_name(uint32_t id, const char *call, const char *name);        /* ui.c */
void ui_tg_name(uint32_t id, const char *name);
void ui_nxdn_name(uint32_t id);

static void trim_copy(char *d, const uint8_t *s, int n)
{
    int k;
    for (k = 0; k < n; k++) d[k] = (char)s[k];
    while (n > 0 && (d[n - 1] == ' ' || d[n - 1] == 0)) n--;
    d[n] = 0;
}

static entry_t *cache_find(int kind, uint32_t id)
{
    unsigned i;
    for (i = 0; i < NCACHE; i++) if (cache[i].state && cache[i].kind == kind && cache[i].id == id) return &cache[i];
    return 0;
}

/* ---- Fs task ---- */

/* binary search; 1 found, 0 not in the database, -1 no card / no file */
static int db_search(int kind, uint32_t id, uint8_t rec[24])
{
    uint8_t h[16];
    int fd, r = -1;
    uint32_t lo, hi;
    if (SD_STATE != 2) return -1;
    SD_POWER(1);
    fd = FS_OPEN(db_path[kind], 0, 0);
    if (fd < 0 && kind < DB_NXDN) fd = FS_OPEN(db_old[kind], 0, 0);
    if (fd >= 0) {
        if (FS_READ(fd, h, 16) == 16 && h[0] == 'D' && h[1] == 'M' && h[2] == 'R' && h[3] == db_magic[kind] && h[8] == 24) {
            hi = (uint32_t)h[4] | (uint32_t)h[5] << 8 | (uint32_t)h[6] << 16 | (uint32_t)h[7] << 24;
            lo = 0; r = 0;
            while (lo < hi) {
                uint32_t mid = lo + (hi - lo) / 2, v;
                if (FS_LSEEK(fd, (int)(16u + mid * 24u), 0) < 0 || FS_READ(fd, rec, 24) != 24) { r = -1; break; }
                v = (uint32_t)rec[0] | (uint32_t)rec[1] << 8 | (uint32_t)rec[2] << 16 | (uint32_t)rec[3] << 24;
                if (v == id) { r = 1; break; }
                if (v < id) lo = mid + 1; else hi = mid;
            }
        }
        FS_CLOSE(fd);
    }
    SD_POWER(0);
    return r;
}

static void do_lookup(uint32_t id, int kind)
{
    uint8_t rec[24];
    int r = db_search(kind, id, rec);
    entry_t *e;
    pending_id[kind] = 0;
    if (r < 0) return;                                  /* no card / no file: asked again next time */
    e = &cache[cache_next++ % NCACHE];
    e->state = 0;
    e->id = id; e->kind = (uint8_t)kind;
    e->a[0] = 0; e->b[0] = 0;
    if (r && kind != DB_TG) { trim_copy(e->a, rec + 4, 8); trim_copy(e->b, rec + 12, 12); }
    if (r && kind == DB_TG) trim_copy(e->b, rec + 4, 20);
    e->state = r ? 1 : 2;
    if (!r) return;
    if (kind == DB_DMR) ui_dmr_name(id, e->a, e->b); else if (kind == DB_TG) ui_tg_name(id, e->b); else ui_nxdn_name(id);
}

static void do_append(const char *dir, const char *path, const char *head, unsigned head_n, const char *text, unsigned n)
{
    int fd;
    if (SD_STATE != 2) return;
    SD_POWER(1);
    FS_MKDIR(dir);                                      /* "exists" error ignored */
    fd = FS_OPEN(path, 0x202, 0);                       /* RDWR | CREAT, as stock */
    if (fd >= 0) {
        int end = FS_LSEEK(fd, 0, 2);
        if (end == 0) FS_WRITE(fd, head, head_n);
        FS_WRITE(fd, text, n);
        FS_CLOSE(fd);
    }
    SD_POWER(0);
}

/* RUBRICS.TXT: the rubric names heard (menu.c rb_cache), one line of RB_ROW bytes per rubric 1..RB_N in order:
   "NN " + name (17, space padded) + CR LF. Written in place, so its size never changes. */
#define RB_N    95
#define RB_NAME 17
#define RB_ROW  22
const char *rubric_cache(int r);                        /* menu.c: name[RB_NAME + 1] */
int rubric_cache_put(int r, const char *name, int file);
static volatile uint8_t rb_state, rb_dirty;             /* state 0 to be loaded, 1 the Fs task has a job, 2 loaded */
static volatile uint8_t rb_fails;                       /* jobs failed in a row: RB_TRIES, then not until something changes */
#define RB_TRIES 5u

/* a card write takes 20..40 ms whatever its size, and other lookups wait for it: blocks of 9 lines, only changed ones */
#define RB_BLK  9
static char rb_old[RB_BLK * RB_ROW], rb_new[RB_BLK * RB_ROW];   /* Fs task only */
/* one line "NN name" (n characters, without its end) of the file into the cache; ignored if heard since power-on */
static void rubric_line(const char *t, int n)
{
    char nm[RB_NAME + 1];
    int i, r;
    while (n > 0 && t[n - 1] == ' ') n--;
    if (n < 4 || t[0] < '0' || t[0] > '9' || t[1] < '0' || t[1] > '9' || t[2] != ' ') return;   /* no name, damaged */
    r = (t[0] - '0') * 10 + t[1] - '0';
    if (r < 1 || r > RB_N) return;
    for (i = 3; i < n; i++) if (t[i] < ' ' || t[i] > '~') return;
    for (i = 0; i <= RB_NAME; i++) nm[i] = i < RB_NAME && 3 + i < n ? t[3 + i] : 0;
    rubric_cache_put(r, nm, 1);
}
/* the file's names into the cache (a name heard since power-on is newer and stays, one from another card does not), by
   lines of any length and end: an editor may have saved it. Lines behind the 95th are remains of a longer file.
   1 = done, 0 = card error */
static int rubrics_read(int fd, int size)
{
    char t[3 + RB_NAME];
    int off, i, n = 0, k = 0, lines = 0;
    if (FS_LSEEK(fd, 0, 0) < 0) return 0;
    for (off = 0; off < size && lines < RB_N; off += k) {
        k = size - off < (int)sizeof rb_old ? size - off : (int)sizeof rb_old;
        if (FS_READ(fd, rb_old, (unsigned)k) != k) return 0;
        for (i = 0; i < k && lines < RB_N; i++) {
            if (rb_old[i] != '\r' && rb_old[i] != '\n') { if (n < (int)sizeof t) t[n++] = rb_old[i]; }
            else if (n) { rubric_line(t, n); n = 0; lines++; }
        }
    }
    if (n && lines < RB_N) rubric_line(t, n);
    return 1;
}
/* rubrics_read, then compare the file with the cache, wr: and write the blocks that differ. 1 = done, 0 = card error.
   *diff: the file differs(ed) */
static int rubrics_sync(int fd, int wr, int *diff)
{
    int r0, r, i, size = FS_LSEEK(fd, 0, 2);
    *diff = 0;
    if (size < 0 || !rubrics_read(fd, size)) return 0;
    for (r0 = 1; r0 <= RB_N; r0 += RB_BLK) {
        int off = (r0 - 1) * RB_ROW, rows = RB_N + 1 - r0 < RB_BLK ? RB_N + 1 - r0 : RB_BLK, len = rows * RB_ROW, same;
        for (r = r0; r < r0 + rows; r++) {
            const char *c = rubric_cache(r);
            char *t = rb_new + (r - r0) * RB_ROW;
            t[0] = (char)('0' + r / 10); t[1] = (char)('0' + r % 10); t[2] = ' ';
            for (i = 0; i < RB_NAME && c[i]; i++) t[3 + i] = c[i];
            for (; i < RB_NAME; i++) t[3 + i] = ' ';
            t[RB_ROW - 2] = '\r'; t[RB_ROW - 1] = '\n';
        }
        same = size >= off + len;
        if (same && (FS_LSEEK(fd, off, 0) < 0 || FS_READ(fd, rb_old, (unsigned)len) != len)) return 0;
        for (i = 0; same && i < len; i++) same = rb_old[i] == rb_new[i];
        if (same) continue;
        *diff = 1;
        if (wr && (FS_LSEEK(fd, off, 0) < 0 || FS_WRITE(fd, rb_new, (unsigned)len) != len)) return 0;
    }
    return 1;
}
static void rubrics_load(void)
{
    int fd, diff = 0, ok = 0, r;
    if (SD_STATE != 2) { rb_state = 0; return; }        /* card gone: again when it is back */
    SD_POWER(1);
    fd = FS_OPEN(rb_path, 0, 0);
    if (fd >= 0) { ok = rubrics_sync(fd, 0, &diff); FS_CLOSE(fd); }
    SD_POWER(0);
    /* no such file, or an error: a few tries, but with names waiting go on (the save reads the file again) */
    if (!ok && !rb_dirty && ++rb_fails < RB_TRIES) { rb_state = 0; return; }
    if (!ok) for (r = 1; r <= RB_N; r++) if (rubric_cache(r)[0]) diff = 1;
    rb_fails = 0;
    if (diff) rb_dirty = 1;
    rb_state = 2;
}
/* reads the file again too: names on it that we do not have must survive, whatever happened to the load. 1 = written */
static int rubrics_write(void)
{
    int fd, ok = 0, diff;
    SD_POWER(1);
    FS_MKDIR(dir_path);
    fd = FS_OPEN(rb_path, 0x202, 0);
    if (fd >= 0) { ok = rubrics_sync(fd, 1, &diff); if (FS_CLOSE(fd) < 0) ok = 0; }
    SD_POWER(0);
    return ok;
}
static void rubrics_save(void)
{
    int k;
    for (k = 0; k < 4 && rb_dirty && SD_STATE == 2; k++) {   /* again for names heard while it was writing */
        rb_dirty = 0;                                   /* before reading them */
        if (!rubrics_write()) { rb_fails++; rb_dirty = 1; break; }   /* again later (sd_rubric_tick) */
        rb_fails = 0;
    }
    rb_state = SD_STATE == 2 ? 2 : 0;
}

/* our events first, everything else to stock (the main loop frees the message) */
void fs_hook(void *m)
{
    msg_hdr_t *h = (msg_hdr_t *)m;
    if (h->ev == EV_LOOKUP) { lookup_msg_t *q = (lookup_msg_t *)m; if (q->kind < DB_N) do_lookup(q->id, (int)q->kind); return; }
    if (h->ev == EV_RB_LOAD) { rubrics_load(); return; }
    if (h->ev == EV_RB_SAVE) { rubrics_save(); return; }
    if (h->ev == EV_APPEND || h->ev == EV_APPEND_PG || h->ev == EV_APPEND_CR) {
        append_msg_t *q = (append_msg_t *)m;
        unsigned n = h->len < APPEND_MAX ? h->len : APPEND_MAX;
        if (h->ev == EV_APPEND) do_append(dir_path, log_path, log_head, sizeof log_head - 1, q->text, n);
        else if (h->ev == EV_APPEND_CR) do_append(dir_path, cr_path, cr_head, sizeof cr_head - 1, q->text, n);
        else do_append(dir_path, pg_path, pg_head, sizeof pg_head - 1, q->text, n);
        return;
    }
    FS_DISPATCH(m);
}

/* ---- requesters (any task except the Fs task) ---- */

static void *msg_new(uint32_t ev, unsigned payload)
{
    msg_hdr_t *q = msg_get(MSG_POOL(MBOX_OF(TASK_ID())), sizeof *q + payload, 1);   /* the caller's pool, as stock c003bbb0 */
    if (!q) return 0;                                   /* a slow card: the caller must not wait for it */
    q->src = (uint16_t)TASK_ID(); q->dst = FS_TASK; q->ev = ev; q->rsv = 0; q->len = (uint16_t)payload;
    return q;
}
static int msg_send(void *q) { return msg_put(FS_TASK, q); }

/* rb_state from -> to, interrupts off (the UI and the DSP-control task both tick); 1 = done */
#ifndef SDLOOK_HOST_TEST
__attribute__((target("arm"), noinline)) static int rb_cas(uint8_t from, uint8_t to)
{
    uint32_t c, t;
    int ok;
    __asm__ volatile("mrs %0, cpsr\n\torr %1, %0, #0xC0\n\tmsr cpsr_c, %1" : "=r"(c), "=r"(t) :: "memory");
    ok = rb_state == from;
    if (ok) rb_state = to;
    __asm__ volatile("msr cpsr_c, %0" :: "r"(c) : "memory");
    return ok;
}
#else
static int rb_cas(uint8_t from, uint8_t to) { if (rb_state != from) return 0; rb_state = to; return 1; }
#endif
/* load the names once the card is there (each time: it may be another card), then save what is new at once. Called
   after every UI message, after every DSP message without a job of ours (pager_poll) and for each new name; a failing
   card gets RB_TRIES tries with a pause between them */
void sd_rubric_tick(void)
{
    static uint32_t skip;
    uint8_t st = rb_state;
    void *q;
    if (st == 1) return;
    if (SD_STATE != 2) { if (rb_cas(st, 0)) rb_fails = 0; return; }
    if (st == 2 && (!rb_dirty || rb_fails >= RB_TRIES)) return;
    if (rb_fails && ++skip % 256u) return;
    if (!rb_cas(st, 1)) return;
    q = msg_new(st ? EV_RB_SAVE : EV_RB_LOAD, 4);
    if (!q || !msg_send(q)) rb_state = st;
}
/* menu.c rubric_learn (DSP-control task): a name was heard. Unchanged, but something is still not saved (a card that
   failed RB_TRIES times): one more try, after the pause */
void sd_rubric_heard(int changed)
{
    if (changed) { rb_fails = 0; rb_dirty = 1; }
    else if (rb_dirty && rb_fails >= RB_TRIES) rb_fails = RB_TRIES - 1u;
    sd_rubric_tick();
}

/* cached answer now (returns 1), or ask the Fs task (the answer arrives via ui_dmr_name / ui_tg_name / ui_nxdn_name) */
static int lookup(int kind, uint32_t id, const char **a, const char **b)
{
    entry_t *e = cache_find(kind, id);
    lookup_msg_t *q;
    if (e) {
        if (e->state != 1) return 0;
        if (a) *a = e->a;
        if (b) *b = e->b;
        return 1;
    }
    if (pending_id[kind] == id || SD_STATE != 2) return 0;
    q = (lookup_msg_t *)msg_new(EV_LOOKUP, 8);
    if (!q) return 0;
    q->id = id; q->kind = (uint32_t)kind;
    pending_id[kind] = id;
    if (!msg_send(q)) pending_id[kind] = 0;
    return 0;
}
int sd_dmr_lookup(uint32_t id, const char **call, const char **name) { return lookup(DB_DMR, id, call, name); }
int sd_tg_lookup(uint32_t id, const char **name) { return lookup(DB_TG, id, 0, name); }
int sd_nxdn_lookup(uint32_t id, const char **call, const char **name) { return lookup(DB_NXDN, id, call, name); }

/* queue one line for LASTHEARD.CSV / PAGES.CSV */
static void log_line(uint32_t ev, const char *s, unsigned n)
{
    append_msg_t *q;
    unsigned i;
    if (SD_STATE != 2 || !n) return;
    if (n > APPEND_MAX) n = APPEND_MAX;
    q = (append_msg_t *)msg_new(ev, n);
    if (!q) return;
    for (i = 0; i < n; i++) q->text[i] = s[i];
    msg_send(q);
}
void sd_log_line(const char *s, unsigned n) { log_line(EV_APPEND, s, n); }
void sd_page_line(const char *s, unsigned n) { log_line(EV_APPEND_PG, s, n); }
void sd_crash_line(const char *s, unsigned n) { log_line(EV_APPEND_CR, s, n); }
