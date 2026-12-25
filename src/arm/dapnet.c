/* DAPNET's Skyper formats, decoded (research: DAPNET Core SkyperProtocol, DE-ASCII7). Pure functions, host-tested by
   src/test/dapnet_test.c. */
#include "dapnet.h"

static int rubric_of(int c) { int r = (c & 0xFF) - 0x1F; return r >= 1 && r <= DAPNET_RUBRICS ? r : -1; }

/* text bytes were sent + 1: back, a result below space (sent as space) is a space, a sharp s (DE-ASCII7 0x7E) "ss" */
static int unshift(const char *t, int n, char *out, int max)
{
    int i, k = 0;
    for (i = 0; i < n && k < max; i++) {
        int c = (t[i] & 0xFF) - 1;
        if (c == 0x7E) { out[k++] = 's'; if (k < max) out[k++] = 's'; continue; }
        out[k++] = (char)(c < 0x20 ? ' ' : c);
    }
    return k;
}

int dapnet_rubric_name(const char *t, int n, int *rubric, char *name, int max)
{
    int r;
    if (n < 4 || t[0] != '1' || t[2] != '*' || (r = rubric_of(t[1])) < 0) return -1;
    *rubric = r;
    return unshift(t + 3, n - 3, name, max);
}

int dapnet_rubric_news(const char *t, int n, int *rubric, int *slot, char *text, int max)
{
    int r, s;
    if (n < 3 || (r = rubric_of(t[0])) < 0) return -1;
    s = (t[1] & 0xFF) - 0x20;
    if (s < 1 || s > DAPNET_SLOTS) return -1;
    *rubric = r; *slot = s;
    return unshift(t + 2, n - 2, text, max);
}

static int put_num(char *out, int k, int max, int v)     /* 1..95 */
{
    if (v > 9 && k < max) out[k++] = (char)('0' + v / 10);
    if (k < max) out[k++] = (char)('0' + v % 10);
    return k;
}
int dapnet_csv(uint32_t ric, const char *t, int n, char *out, int max)
{
    int r, s = 0, k = 0;
    if (ric == DAPNET_RIC_NEWS) { if (dapnet_rubric_news(t, n, &r, &s, out, 0) < 0) return -1; }
    else if (ric != DAPNET_RIC_NAME || dapnet_rubric_name(t, n, &r, out, 0) < 0) return -1;
    k = put_num(out, k, max, r);
    if (s) { if (k < max) out[k++] = '/'; k = put_num(out, k, max, s); }
    if (k < max) out[k++] = ':';
    if (k < max) out[k++] = ' ';
    return k + (s ? unshift(t + 2, n - 2, out + k, max - k) : unshift(t + 3, n - 3, out + k, max - k));
}

static int two(const char *p, int lo, int hi)
{
    int v;
    if (p[0] < '0' || p[0] > '9' || p[1] < '0' || p[1] > '9') return -1;
    v = (p[0] - '0') * 10 + (p[1] - '0');
    return v >= lo && v <= hi ? v : -1;
}

int dapnet_time(const char *t, int n, uint8_t ymdhms[6])
{
    int sp = n - 12, i, h, mi, s, d, mo, y;
    if (sp < 1 || sp > 3) return -1;
    for (i = 0; i < sp; i++) if (t[6 + i] != ' ') return -1;
    h = two(t, 0, 23); mi = two(t + 2, 0, 59); s = two(t + 4, 0, 59);
    d = two(t + 6 + sp, 1, 31); mo = two(t + 8 + sp, 1, 12); y = two(t + 10 + sp, 0, 99);
    if (h < 0 || mi < 0 || s < 0 || d < 0 || mo < 0 || y < 0) return -1;
    {   /* days in the month (20yy: every year divisible by 4 is a leap year) */
        static const uint8_t dim[12] = { 31, 29, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31 };
        if (d > dim[mo - 1] || (mo == 2 && d == 29 && y % 4)) return -1;
    }
    ymdhms[0] = (uint8_t)y; ymdhms[1] = (uint8_t)mo; ymdhms[2] = (uint8_t)d;
    ymdhms[3] = (uint8_t)h; ymdhms[4] = (uint8_t)mi; ymdhms[5] = (uint8_t)s;
    return 0;
}
