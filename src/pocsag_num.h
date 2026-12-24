/* Text for a numeric POCSAG page: digits, space, '-', '(' and ')' (ITU-R M.584's 4-bit set without its spare and
 * urgency characters), at least one digit. Shared by the ARM (refuses other text) and the DSP. */
#ifndef POCSAG_NUM_H
#define POCSAG_NUM_H
static inline int pocsag_numeric(const char *t, int n)
{
    int i, digits = 0;
    for (i = 0; i < n && t[i]; i++) {
        if (t[i] >= '0' && t[i] <= '9') digits++;
        else if (t[i] != ' ' && t[i] != '-' && t[i] != '(' && t[i] != ')') return 0;
    }
    return digits > 0;
}
#endif
