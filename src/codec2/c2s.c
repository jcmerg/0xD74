/*
 * Staged Codec2 3200 decoder, see c2s.h. Uses the vendored Codec2 internals (LGPL-2.1); this file is part of
 * the TH-D74 DSP project.
 */
#include "c2s.h"
#include "codec2.h"
#include "codec2_internal.h"
#include "defines.h"
#include "quantise.h"
#include "interp.h"
#include "lsp.h"
#include "phase.h"
#include "postfilter.h"
#include "sine.h"
#include "c2_up6.h"
#include "c2_cos512.h"
#include "c2_dec2.h"
#include "nlp.h"
#include "lpc.h"
#include "../vocoder/m_inline.h"
#define C2S_EQ 64                     /* encoded frames held for the TX (1.28 s): speech waits through the
                                         D-STAR prelude, M17 preamble, LSF and silent lead-in, and drains after PTT release */
#define PMAX_NLP_IN 64                /* nlp: m_pitch / DEC at 8 kHz */
#include <string.h>

/* output level: Codec2 reproduces the speech level it was given, which on M17 reflectors is hot (measured on the radio
   2026-12-20: ~24 dB above the AMBE+2 decoder's output): x2 clipped the 16-bit output on loud stations. Kept 6 dB
   below unity for headroom; the speaker level is set after decoding (hook.c C2_LVL) */
/* Codec2's post filter lifts 0-1 kHz by 3 dB (x 1.4). Through the radio's speaker M17 then sounded dull and quieter than
   DMR at the same level (user, echo 2026-12-24); without it the spectrum is close to AMBE+2's. 1.4f = as Codec2 */
#ifndef C2S_BASS
#define C2S_BASS 1.0f
#endif
#ifndef C2S_OUT_GAIN
#define C2S_OUT_GAIN 0.5f
#endif

struct c2s {
    struct CODEC2 *c2;
    uint8_t  q[C2S_QLEN][C2S_FRAME_BYTES];
    int      qh, qt, stage;          /* stage 0 = idle / start the next queued frame */
    MODEL    model[2];
    float    lsps[2][LPC_ORD], e[2], ak[2][LPC_ORD + 1];
    union {                          /* decoder scratch / encoder spectrum: never both (half duplex) */
        struct {
            float Awr[FFT_ENC / 2 + 1], Awi[FFT_ENC / 2 + 1];   /* A(e^jw) of the current half, bins 0..256 */
            float Pw[FFT_ENC / 2], Ww[FFT_ENC / 2], Wi[FFT_ENC / 2];
        };
        struct {                     /* encoder */
            COMP  eSw[FFT_ENC];      /* DFT of the analysis window (one 10 ms half) */
            float nxw[PMAX_NLP_IN];  /* pitch estimator: windowed decimated input */
            float nmag[NLP_STAGE_BINS];   /* its |DFT|^2 */
            float eR[LPC_ORD + 1];   /* autocorrelation */
        };
    };
    float    e_before;
    float    ur[MAX_AMP + 1], ui[MAX_AMP + 1];   /* harmonic phases as unit phasors (cos phi, sin phi) */
    int      nb;                     /* synthesis: distinct non-zero bins */
    int16_t  sb[MAX_AMP];
    float    sr[MAX_AMP], si[MAX_AMP];
    float    sw[2 * 80];             /* the 160 inverse-DFT samples synthesise() uses */
    int16_t  pcm[C2S_PCM];
    uint32_t pw, pr;                 /* 8 kHz ring write / read counts */
    int      playing, up_ph;
    float    hist[C2_UP_TAPS];
    uint32_t n_in, n_dec, n_under, n_drop;
    /* encoder (TX): 8 kHz input in pcm[0..159] (filling) and pcm[160..319] (frame being encoded), 16 kHz
       decimator ring in sw[0..63] (mirrored at +32), model[0], lsps[0], ak[0] as work space */
    int      enc, est, ein, eph, edi;
    float    epitch;
    uint8_t  ebits[C2S_FRAME_BYTES], eq[C2S_EQ][C2S_FRAME_BYTES];
    int      eqh, eqn;
    uint32_t n_enc, n_edrop, n_eunder, e_peak;
};

static c2s_t c2s_inst;

/* ear_protection(): static in codec2.c, same code */
static void ear_protect(float *x, int n)
{
    float mx = 0.0f, over, g;
    int i;
    for (i = 0; i < n; i++) if (x[i] > mx) mx = x[i];
    over = mx / 30000.0f;
    if (over > 1.0f) { g = 1.0f / (over * over); for (i = 0; i < n; i++) x[i] *= g; }
}

/* x^y for x > 0 via log2 / exp2 polynomials (|log2 error| 2e-6): the post filter's powf, 256 per 10 ms.
   Branch- and division-free so the loop around it software-pipelines on the C674x. */
static inline float fast_pow(float x, float y)
{
    union { float f; uint32_t u; } v, w;
    float t, l2, z, f, p;
    int i;
    v.f = x > 1e-30f ? x : 1e-30f;
    t = (float)(int)((v.u >> 23) & 255) - 127.0f;
    v.u = (v.u & 0x7FFFFFu) | 0x3F800000u;           /* mantissa m in [1, 2) */
    f = v.f - 1.0f;
    l2 = t + f * (1.442475475f + f * (-0.7175589763f + f * (0.4555302717f + f * (-0.2746275619f
         + f * (0.1193008798f + f * -0.02512376965f))))) + 2.117247699e-06f;
    z = l2 * y;
    z = z > 126.0f ? 126.0f : z < -126.0f ? -126.0f : z;
    i = (int)(z + 128.0f) - 128;                      /* floor */
    f = z - (float)i;
    p = 1.000000003f + f * (0.6931469289f + f * (0.2402305009f + f * (0.05548042915f + f * (0.009684577478f
        + f * (0.001238783147f + f * 0.0002187751647f)))));
    w.u = (uint32_t)(i + 127) << 23;
    return p * w.f;
}

/* X[k] = sum_n x[n] e^(-j 2 pi k n / 512), k = 0..nk-1, for a short x (n = 0..len-1). 8 bins at a time in
   registers, taps inner, running table indices: no stores inside the loop (the C674x GCC does not software-
   pipeline these loops and serialises loads behind stores it cannot disambiguate). */
__attribute__((noinline)) static void dft_short(const float *x, int len, float *restrict Xr, float *restrict Xi, int nk)
{
    int k0, n, s;
    for (k0 = 0; k0 < nk; k0 += 8) {
        float cr[8], ci[8];
        unsigned id[8];
        for (s = 0; s < 8; s++) { cr[s] = x[0]; ci[s] = 0.0f; id[s] = 0; }
        for (n = 1; n < len; n++) {
            const float a = x[n];
            for (s = 0; s < 8; s++) {
                id[s] += (unsigned)(k0 + s);
                cr[s] += a * c2_cos512[id[s] & 511];
                ci[s] -= a * c2_cos512[(id[s] - 128u) & 511];
            }
        }
        for (s = 0; s < 8; s++) if (k0 + s < nk) { Xr[k0 + s] = cr[s]; Xi[k0 + s] = ci[s]; }
    }
}

/* stage 0: as the first half of codec2_decode_3200 */
__attribute__((noinline)) static void st_unpack(c2s_t *d, const uint8_t *bits)
{
    struct CODEC2 *c2 = d->c2;
    int lspd_indexes[LPC_ORD], Wo_index, e_index, i, j;
    unsigned int nbit = 0;
    for (i = 0; i < 2; i++) for (j = 1; j <= MAX_AMP; j++) d->model[i].A[j] = 0.0f;
    d->model[0].voiced = unpack(bits, &nbit, 1);
    d->model[1].voiced = unpack(bits, &nbit, 1);
    Wo_index = unpack(bits, &nbit, WO_BITS);
    d->model[1].Wo = decode_Wo(&c2->c2const, Wo_index, WO_BITS);
    d->model[1].L = PI / d->model[1].Wo;
    e_index = unpack(bits, &nbit, E_BITS);
    d->e[1] = decode_energy(e_index, E_BITS);
    for (i = 0; i < LSPD_SCALAR_INDEXES; i++) lspd_indexes[i] = unpack(bits, &nbit, lspd_bits(i));
    decode_lspds_scalar(&d->lsps[1][0], lspd_indexes, LPC_ORD);
    interp_Wo(&d->model[0], &c2->prev_model_dec, &d->model[1], c2->c2const.Wo_min);
    d->e[0] = interp_energy(c2->prev_e_dec, d->e[1]);
    interpolate_lsp_ver2(&d->lsps[0][0], c2->prev_lsps_dec, &d->lsps[1][0], 0.5, LPC_ORD);
}

/* aks_to_M2() + lpc_post_filter() (pf on, bass boost C2S_BASS) in four pieces; the two 512-point FFTs of the
   11-tap LPC polynomials become direct DFTs */
__attribute__((noinline)) static void st_amp_a(c2s_t *d, int h)            /* A(e^jw), P(w) = 1 / |A|^2 */
{
    int i;
    dft_short(&d->ak[h][0], LPC_ORD + 1, d->Awr, d->Awi, FFT_ENC / 2 + 1);
    for (i = 0; i < FFT_ENC / 2; i++)
        d->Pw[i] = mi_divf(1.0f, d->Awr[i] * d->Awr[i] + d->Awi[i] * d->Awi[i] + 1E-6f);   /* inline: L1P, see m_inline.h */
}
__attribute__((noinline)) static void st_amp_b(c2s_t *d, int h)            /* weighting filter W(e^jw) = A(e^jw / gamma) */
{
    struct CODEC2 *c2 = d->c2;
    float x[LPC_ORD + 1], coeff = c2->gamma, e = 1E-4f;
    int i;
    x[0] = d->ak[h][0];
    for (i = 1; i <= LPC_ORD; i++) { x[i] = d->ak[h][i] * coeff; coeff *= c2->gamma; }
    dft_short(x, LPC_ORD + 1, d->Ww, d->Wi, FFT_ENC / 2);
    for (i = 0; i < FFT_ENC / 2; i++) d->Ww[i] = d->Ww[i] * d->Ww[i] + d->Wi[i] * d->Wi[i];
    for (i = 0; i < FFT_ENC / 2; i++) e += d->Pw[i];
    d->e_before = e;
}
/* post filter, bins i0..i1-1: Pw *= (Ww Pw)^beta (= Rw^(2 beta), Rw = sqrt(Ww Pw)) */
__attribute__((noinline)) static void st_amp_c(c2s_t *d, int i0, int i1)
{
    float beta = d->c2->beta, *restrict Pw = d->Pw;
    const float *restrict Ww = d->Ww;
    int i;
    for (i = i0; i < i1; i++) Pw[i] *= fast_pow(Ww[i] * Pw[i], beta);
}
__attribute__((noinline)) static void st_amp_d(c2s_t *d, int h)            /* band energies -> harmonic amplitudes, LPC correction */
{
    MODEL *model = &d->model[h];
    float r = TWO_PI / FFT_ENC, e = 1E-4f, gain;
    int m, i;
    for (i = 0; i < FFT_ENC / 2; i++) e += d->Pw[i];           /* post filter: normalise energy, bass boost */
    gain = d->e_before / e * d->e[h];
    for (i = 0; i < FFT_ENC / 2; i++) d->Pw[i] *= gain;
    for (i = 0; i < FFT_ENC / 8; i++) d->Pw[i] *= C2S_BASS * C2S_BASS;
    for (m = 1; m <= model->L; m++) {
        int am = (int)((m - 0.5) * model->Wo / r + 0.5), bm = (int)((m + 0.5) * model->Wo / r + 0.5);
        float Em = 0.0f;
        if (bm > FFT_ENC / 2) bm = FFT_ENC / 2;
        for (i = am; i < bm; i++) Em += d->Pw[i];
        model->A[m] = sqrtf(Em);
    }
    apply_lpc_correction(model);
}

/* 1 / sqrt(x), x > 0: bit estimate + 3 Newton steps (rel. error < 1e-7) */
static inline float rsqrt(float x)
{
    union { float f; uint32_t u; } v;
    float y;
    v.f = x; v.u = 0x5F3759DFu - (v.u >> 1); y = v.f;
    y = y * (1.5f - 0.5f * x * y * y);
    y = y * (1.5f - 0.5f * x * y * y);
    return y * (1.5f - 0.5f * x * y * y);
}
/* random phase (codec2_rand(), same call order as Codec2) as a phasor from the 512-entry table */
static inline void rand_phasor(float *c, float *s)
{
    unsigned idx = ((unsigned)codec2_rand() * 512u) / (CODEC2_RAND_MAX + 1u);
    *c = c2_cos512[idx & 511]; *s = c2_cos512[(idx - 128u) & 511];
}

/* sample_phase() + phase_synth_zero_order(), keeping each phase as a unit phasor (atan2f, then cosf / sinf of the
   result in synthesise(), is a normalisation); voiced excitation phases by complex rotation */
__attribute__((noinline)) static void st_phase(c2s_t *d, int h)
{
    MODEL *model = &d->model[h];
    float *ex = &d->c2->ex_phase, r = TWO_PI / FFT_ENC, er = 1.0f, ei = 0.0f, c1 = 1.0f, s1 = 0.0f;
    int m;
    *ex += model->Wo * d->c2->n_samp;
    *ex -= TWO_PI * floorf(*ex / TWO_PI + 0.5f);
    if (model->voiced) { c1 = cosf(*ex); s1 = sinf(*ex); }
    for (m = 1; m <= model->L; m++) {
        int b = (int)(m * model->Wo / r + 0.5);
        float hr = d->Awr[b], hi = -d->Awi[b], ar, ai, mag2;          /* H = conj(A[b]) */
        if (model->voiced) { float t = er * c1 - ei * s1; ei = er * s1 + ei * c1; er = t; }   /* e^(j m ex) */
        else rand_phasor(&er, &ei);
        ar = hr * er - hi * ei; ai = hi * er + hr * ei;
        mag2 = ar * ar + ai * ai;
        if (mag2 > 1e-30f) { float ig = rsqrt(mag2); d->ur[m] = ar * ig; d->ui[m] = ai * ig; }
        else { d->ur[m] = 1.0f; d->ui[m] = 0.0f; }
    }
}
/* postfilter(): background estimate; voiced harmonics below it get a random phase */
__attribute__((noinline)) static void st_post(c2s_t *d, int h)
{
    MODEL *model = &d->model[h];
    float e = 1E-12f, thresh, *bg = &d->c2->bg_est;
    int m;
    for (m = 1; m <= model->L; m++) e += model->A[m] * model->A[m];
    e = 10.0f * log10f(e / model->L);
    if (e < 40.0f && !model->voiced) *bg = *bg * (1.0f - 0.1f) + e * 0.1f;
    thresh = POW10F((*bg + 6.0f) / 20.0f);
    if (model->voiced)
        for (m = 1; m <= model->L; m++)
            if (model->A[m] < thresh) rand_phasor(&d->ur[m], &d->ui[m]);
}

/* synthesise(): frequency-domain harmonics (later ones win a shared bin, as Sw_[b] = ...) */
__attribute__((noinline)) static void st_syn_bins(c2s_t *d, int h)
{
    MODEL *model = &d->model[h];
    int l, k;
    d->nb = 0;
    for (l = 1; l <= model->L; l++) {
        int b = (int)(l * model->Wo * FFT_DEC / TWO_PI + 0.5);
        float re = model->A[l] * d->ur[l], im = model->A[l] * d->ui[l];
        if (b > FFT_DEC / 2 - 1) b = FFT_DEC / 2 - 1;
        k = d->nb;                                   /* bins never decrease with l: a repeat is the last one */
        if (k > 0 && d->sb[k - 1] == b) k--; else d->nb++;
        d->sb[k] = (int16_t)b; d->sr[k] = re; d->si[k] = im;
    }
}
/* inverse real DFT (kiss_fftri scaling) at the 160 samples the overlap-add uses: sw[k] = x[(433 + k) mod 512]
   (x[433..511], then x[0..80]); x[n] = 2 sum_b (Xr cos(2 pi b n / 512) - Xi sin(2 pi b n / 512)), bins 3..255.
   Harmonics j0..j1-1 are added into all 160 samples (stage pieces split the harmonics); 8 samples at a time in
   register accumulators with the harmonics inner, so the loop body has no stores. */
__attribute__((noinline)) static void st_syn_idft(c2s_t *d, int j0, int j1)
{
    float *restrict sw = d->sw;
    const int16_t *sb = d->sb;
    const float *sr = d->sr, *si = d->si;
    int j, k0, s;
    if (j0 == 0) for (k0 = 0; k0 < 160; k0++) sw[k0] = 0.0f;
    if (j1 > d->nb) j1 = d->nb;
    if (j0 >= j1) return;
    for (k0 = 0; k0 < 160; k0 += 8) {
        float ac[8], as[8];
        for (s = 0; s < 8; s++) { ac[s] = 0.0f; as[s] = 0.0f; }
        for (j = j0; j < j1; j++) {
            const unsigned b = (unsigned)sb[j];
            const float xr = sr[j], xi = si[j];
            unsigned idx = b * (433u + (unsigned)k0);
            for (s = 0; s < 8; s++) {
                ac[s] += xr * c2_cos512[idx & 511];
                as[s] += xi * c2_cos512[(idx - 128u) & 511];
                idx += b;
            }
        }
        for (s = 0; s < 8; s++) sw[k0 + s] += 2.0f * (ac[s] - as[s]);
    }
}
__attribute__((noinline)) static void st_syn_ola(c2s_t *d, int h, int16_t *out)
{
    struct CODEC2 *c2 = d->c2;
    float *Sn_ = c2->Sn_, *Pn = c2->Pn;
    int i, n = c2->n_samp;
    for (i = 0; i < n - 1; i++) Sn_[i] = Sn_[i + n];          /* shift */
    Sn_[n - 1] = 0.0f;
    for (i = 0; i < n - 1; i++) Sn_[i] += d->sw[i] * Pn[i];
    for (i = n - 1; i < 2 * n; i++) Sn_[i] = d->sw[i] * Pn[i];
    ear_protect(Sn_, n);
    for (i = 0; i < n; i++) {
        float v = Sn_[i];
        int16_t s = (int16_t)(v > 32767.0f ? 32767 : v < -32767.0f ? -32767 : (int)v);
        if (out) out[i] = s;
        else d->pcm[(d->pw + (uint32_t)i) & (C2S_PCM - 1)] = s;
    }
    if (!out) d->pw += (uint32_t)n;
    if (h == 1) {                                    /* frame done: update decoder memories */
        c2->prev_model_dec = d->model[1];
        c2->prev_e_dec = d->e[1];
        for (i = 0; i < LPC_ORD; i++) c2->prev_lsps_dec[i] = d->lsps[1][i];
    }
}

/* one frame = 2 + 2 x 13 stages, each a small fraction of a 0.5 ms DSP block */
enum { K_AMP_A, K_AMP_B, K_AMP_C0, K_AMP_C1, K_AMP_D, K_PHASE, K_POST, K_BINS, K_IDFT0, K_IDFT1, K_IDFT2, K_IDFT3, K_OLA,
       C2S_HALF_STAGES };
#define C2S_STAGES (2 + 2 * C2S_HALF_STAGES)
static void run_stage(c2s_t *d, int st, const uint8_t *bits, int16_t *out)
{
    int h;
    if (st == 0) { st_unpack(d, bits); lsp_to_lpc(&d->lsps[0][0], &d->ak[0][0], LPC_ORD); return; }
    if (st == 1) { lsp_to_lpc(&d->lsps[1][0], &d->ak[1][0], LPC_ORD); return; }
    st -= 2; h = st / C2S_HALF_STAGES;
    switch (st % C2S_HALF_STAGES) {
    case K_AMP_A:  st_amp_a(d, h); break;
    case K_AMP_B:  st_amp_b(d, h); break;
    case K_AMP_C0: st_amp_c(d, 0, FFT_ENC / 4); break;
    case K_AMP_C1: st_amp_c(d, FFT_ENC / 4, FFT_ENC / 2); break;
    case K_AMP_D:  st_amp_d(d, h); break;
    case K_PHASE:  st_phase(d, h); break;
    case K_POST:   st_post(d, h); break;
    case K_BINS:   st_syn_bins(d, h); break;
    case K_IDFT0:  st_syn_idft(d, 0, 20); break;     /* L <= 80 harmonics in 4 pieces */
    case K_IDFT1:  st_syn_idft(d, 20, 40); break;
    case K_IDFT2:  st_syn_idft(d, 40, 60); break;
    case K_IDFT3:  st_syn_idft(d, 60, MAX_AMP); break;
    default:       st_syn_ola(d, h, out ? out + 80 * h : 0);
    }
}

int c2s_step(c2s_t *d)
{
    if (d->enc) return 0;
    if (d->stage == 0) {
        if (d->qh == d->qt) return 0;
        if ((uint32_t)(d->pw - d->pr) + 160u > C2S_PCM) return 0;   /* no room for the output yet */
        run_stage(d, 0, d->q[d->qh], 0);
        d->qh = (d->qh + 1) % C2S_QLEN;
        d->stage = 1;
        return 1;
    }
    run_stage(d, d->stage, 0, 0);
    if (++d->stage == C2S_STAGES) { d->stage = 0; d->n_dec++; }
    return 1;
}

void c2s_decode_frame(c2s_t *d, const uint8_t bits[C2S_FRAME_BYTES], int16_t pcm[160])
{
    int st;
    for (st = 0; st < C2S_STAGES; st++) run_stage(d, st, bits, pcm);
}

int c2s_push(c2s_t *d, const uint8_t bits[C2S_FRAME_BYTES])
{
    int nt = (d->qt + 1) % C2S_QLEN, i;
    d->n_in++;
    if (nt == d->qh) { d->n_drop++; return 0; }
    for (i = 0; i < C2S_FRAME_BYTES; i++) d->q[d->qt][i] = bits[i];
    d->qt = nt;
    return 1;
}

/* 48 kHz output: polyphase interpolation (6 output samples per 8 kHz input sample) */
int c2s_render48(c2s_t *d, int16_t *out, int n)
{
    int i, k;
    uint32_t avail = d->pw - d->pr;
    if (!d->playing && avail >= C2S_PREBUF) d->playing = 1;
    if (!d->playing) { for (i = 0; i < n; i++) out[i] = 0; return 0; }
    for (i = 0; i < n; i++) {
        float acc = 0;
        if (d->up_ph == 0) {                         /* next 8 kHz input sample into the history */
            float x = 0;
            if (d->pw != d->pr) { x = (float)d->pcm[d->pr & (C2S_PCM - 1)]; d->pr++; }
            else { d->n_under++; d->playing = 0; }
            for (k = C2_UP_TAPS - 1; k > 0; k--) d->hist[k] = d->hist[k - 1];
            d->hist[0] = x;
        }
        for (k = 0; k < C2_UP_TAPS; k++) acc += c2_up6[d->up_ph][k] * d->hist[k];
        acc *= C2S_OUT_GAIN;
        out[i] = (int16_t)(acc > 32767.0f ? 32767 : acc < -32768.0f ? -32768 : (int)acc);
        if (++d->up_ph == C2_UP_L) d->up_ph = 0;
    }
    return 1;
}

int c2s_stage(const c2s_t *d) { return d->stage; }

/* ---------------- encoder (M17 TX): codec2_encode_3200 in 10 stages ---------------- */

void c2s_enc_start(c2s_t *d)
{
    struct CODEC2 *c2 = d->c2;
    int i;
    d->enc = 1; d->est = -1; d->ein = 0; d->eph = 0; d->edi = 0;
    d->qh = d->qt = 0; d->stage = 0; d->playing = 0;          /* the decoder stops */
    d->eqh = d->eqn = 0;
    for (i = 0; i < 64; i++) d->sw[i] = 0.0f;
    for (i = 0; i < c2->m_pitch; i++) c2->Sn[i] = 1.0f;       /* as codec2_create */
    c2->prev_f0_enc = 1.0f / P_MAX_S;
    c2->xq_enc[0] = c2->xq_enc[1] = 0.0f;
}

void c2s_enc_stop(c2s_t *d) { d->enc = 0; d->est = -1; d->eqh = d->eqn = 0; }

/* 16 kHz float input (n samples), x gain -> 8 kHz shorts; a full 160-sample frame starts the encoder (or is dropped
   when the previous one is still being encoded) */
void c2s_enc_pcm16k(c2s_t *d, const float *x, int n, float gain)
{
    float *ring = d->sw;
    int i, k;
    for (i = 0; i < n; i++) {
        float v = x[i] * gain;
        uint32_t a = (uint32_t)(v < 0 ? -v : v);
        if (a > d->e_peak) d->e_peak = a;
        ring[d->edi] = v; ring[d->edi + 32] = v;               /* 32-sample ring, mirrored */
        d->edi = (d->edi + 1) & 31;
        if (++d->eph == 2) {                                    /* every 2nd input sample: one output sample */
            float acc = 0.0f;
            const float *w = &ring[d->edi + 32 - C2_DEC2_TAPS];  /* oldest .. newest */
            d->eph = 0;
            for (k = 0; k < C2_DEC2_TAPS; k++) acc += c2_dec2[k] * w[k];
            d->pcm[d->ein++] = (int16_t)(acc > 32767.0f ? 32767 : acc < -32767.0f ? -32767 : (int)acc);
            if (d->ein == 160) {
                d->ein = 0;
                if (d->est >= 0) { d->n_edrop++; continue; }
                for (k = 0; k < 160; k++) d->pcm[160 + k] = d->pcm[k];
                d->est = 0;
            }
        }
    }
}

/* analyse_one_frame() + the LPC / LSP half of codec2_encode_3200 in small pieces (each well under a 139k-cycle DSP
   block); h = 10 ms half. Differences from Codec2: dft_speech's 512-point FFT is a staged 256-point complex FFT of
   the real input (two pieces), nlp's FFT a direct DFT at the bins it reads (nlp_stage_*), autocorrelation with
   independent partial sums, lpc_to_lsp with a fixed-order Chebyshev evaluation. */
void hs_pitch_refinement(MODEL *model, COMP Sw[], float pmin, float pmax, float pstep);   /* sine.c */

/* 256-point radix-2 DIT FFT stages s0..s1-1 (stage s: butterflies of span 2^s) on z (bit-reversed order input) */
static void fft256_stages(COMP *z, int s0, int s1)
{
    int s, i, j;
    for (s = s0; s < s1; s++) {
        int half = 1 << s, len = half << 1, step = 256 >> (s + 1);   /* twiddle e^(-j 2 pi j step / 256) */
        for (j = 0; j < half; j++) {
            unsigned t = (unsigned)(2 * j * step);                    /* index in the 512-entry table */
            float wr = c2_cos512[t & 511], wi = -c2_cos512[(t - 128u) & 511];
            for (i = j; i < 256; i += len) {
                COMP u = z[i], v = z[i + half], x;
                x.real = v.real * wr - v.imag * wi; x.imag = v.real * wi + v.imag * wr;
                z[i].real = u.real + x.real; z[i].imag = u.imag + x.imag;
                z[i + half].real = u.real - x.real; z[i + half].imag = u.imag - x.imag;
            }
        }
    }
}
static unsigned bitrev8(unsigned v)
{
    v = ((v & 0xF0u) >> 4) | ((v & 0x0Fu) << 4); v = ((v & 0xCCu) >> 2) | ((v & 0x33u) << 2);
    return ((v & 0xAAu) >> 1) | ((v & 0x55u) << 1);
}
/* dft_speech(), first piece: windowed speech arranged as dft_speech does (centred on n = 0), packed as 256 complex
   samples z[n] = x[2n] + j x[2n+1] in bit-reversed order, FFT stages 0..3 */
__attribute__((noinline)) static void enc_fft_a(c2s_t *d, int h)
{
    struct CODEC2 *c2 = d->c2;
    const int16_t *sp = &d->pcm[160 + 80 * h];
    float *Sn = c2->Sn, *w = c2->w, x0, x1;
    int i, n = c2->n_samp, m = c2->m_pitch, nw = c2->c2const.nw;
    for (i = 0; i < m - n; i++) Sn[i] = Sn[i + n];
    for (i = 0; i < n; i++) Sn[i + m - n] = sp[i];
    for (i = 0; i < 256; i++) {
        int a = 2 * i, b = 2 * i + 1;          /* x[k]: k < nw/2 -> Sn[k + m/2] w[..]; k >= 512 - nw/2 -> first half */
        x0 = a < nw / 2 ? Sn[a + m / 2] * w[a + m / 2] : a >= FFT_ENC - nw / 2 ? Sn[a - (FFT_ENC - nw / 2) + m / 2 - nw / 2] * w[a - (FFT_ENC - nw / 2) + m / 2 - nw / 2] : 0.0f;
        x1 = b < nw / 2 ? Sn[b + m / 2] * w[b + m / 2] : b >= FFT_ENC - nw / 2 ? Sn[b - (FFT_ENC - nw / 2) + m / 2 - nw / 2] * w[b - (FFT_ENC - nw / 2) + m / 2 - nw / 2] : 0.0f;
        d->eSw[bitrev8((unsigned)i)].real = x0; d->eSw[bitrev8((unsigned)i)].imag = x1;
    }
    fft256_stages(d->eSw, 0, 4);
}
/* second piece: FFT stages 4..7, then the real-input split: X[k] = E[k] + e^(-j 2 pi k / 512) O[k], k = 0..256,
   E = (Z[k] + conj Z[256-k]) / 2, O = (Z[k] - conj Z[256-k]) / 2j; in place, pairwise (k, 256 - k) */
__attribute__((noinline)) static void enc_fft_b(c2s_t *d)
{
    COMP *z = d->eSw;
    int k;
    fft256_stages(z, 4, 8);
    {
        COMP z0 = z[0];
        z[0].real = z0.real + z0.imag; z[0].imag = 0.0f;             /* X[0] */
        z[256].real = z0.real - z0.imag; z[256].imag = 0.0f;         /* X[256] */
    }
    for (k = 1; k <= 128; k++) {
        COMP a = z[k], b = z[256 - k];
        float er = 0.5f * (a.real + b.real), ei = 0.5f * (a.imag - b.imag);     /* E[k] */
        float or_ = 0.5f * (a.imag + b.imag), oi = -0.5f * (a.real - b.real);   /* O[k] */
        float wr = c2_cos512[k & 511], wi = -c2_cos512[((unsigned)k - 128u) & 511];   /* e^(-j 2 pi k / 512) */
        float tr = wr * or_ - wi * oi, ti = wr * oi + wi * or_;
        /* X[256 - k] = conj(E[k]) + e^(-j 2 pi (256-k)/512) conj(O[k]) = conj(E[k]) - conj(W^k O[k]) */
        z[k].real = er + tr; z[k].imag = ei + ti;
        z[256 - k].real = er - tr; z[256 - k].imag = -(ei - ti);
    }
    /* negative frequencies (real input: X[512 - k] = conj X[k]): hs_pitch_refinement() tests pitches above the
       one L was set from, so its top harmonics reach bins up to ~340 */
    for (k = 257; k < FFT_ENC; k++) { z[k].real = z[FFT_ENC - k].real; z[k].imag = -z[FFT_ENC - k].imag; }
}
__attribute__((noinline)) static void enc_nlp_prep(c2s_t *d)
{
    nlp_stage_prep(d->c2->nlp, d->c2->Sn, d->c2->n_samp, d->nxw);
}
/* |DFT|^2 of the 64 windowed decimated samples (zero-padded to 512) at bins k0..k1-1: 8 bins at a time */
__attribute__((noinline)) static void enc_nlp_dft(c2s_t *d, int k0, int k1)
{
    int k, n, s;
    for (k = k0; k < k1; k += 8) {
        float cr[8], ci[8];
        unsigned id[8];
        for (s = 0; s < 8; s++) { cr[s] = 0.0f; ci[s] = 0.0f; id[s] = 0; }
        for (n = 0; n < PMAX_NLP_IN; n++) {
            const float a = d->nxw[n];
            for (s = 0; s < 8; s++) {
                cr[s] += a * c2_cos512[id[s] & 511];
                ci[s] -= a * c2_cos512[(id[s] - 128u) & 511];
                id[s] += (unsigned)(k + s);
            }
        }
        for (s = 0; s < 8; s++) if (k + s < k1) d->nmag[k + s] = cr[s] * cr[s] + ci[s] * ci[s];
    }
}
__attribute__((noinline)) static void enc_nlp_pick(c2s_t *d)
{
    nlp_stage_pick(d->c2->nlp, d->nmag, &d->epitch, &d->c2->prev_f0_enc);
    d->model[0].Wo = TWO_PI / d->epitch;
    d->model[0].L = PI / d->model[0].Wo;
}
/* two_stage_pitch_refinement(), coarse then fine */
__attribute__((noinline)) static void enc_refine(c2s_t *d, int fine)
{
    MODEL *model = &d->model[0];
    float p = TWO_PI / model->Wo;
    if (!fine) { hs_pitch_refinement(model, d->eSw, p - 5, p + 5, 1.0f); return; }
    hs_pitch_refinement(model, d->eSw, p - 1, p + 1, 0.25f);
    if (model->Wo < TWO_PI / d->c2->c2const.p_max) model->Wo = TWO_PI / d->c2->c2const.p_max;
    if (model->Wo > TWO_PI / d->c2->c2const.p_min) model->Wo = TWO_PI / d->c2->c2const.p_min;
    model->L = floorf(PI / model->Wo);
    if (model->Wo * model->L >= 0.95 * PI) model->L--;
}
__attribute__((noinline)) static void enc_amps(c2s_t *d)
{
    estimate_amplitudes(&d->model[0], d->eSw, d->c2->W, 0);
}
__attribute__((noinline)) static void enc_voicing(c2s_t *d, int h)
{
    unsigned int nbit = (unsigned)h;
    est_voicing_mbe(&d->c2->c2const, &d->model[0], d->eSw, d->c2->W);
    if (h == 0) memset(d->ebits, 0, sizeof d->ebits);
    pack(d->ebits, &nbit, d->model[0].voiced, 1);
}
/* speech_to_uq_lsps(), first piece: windowed speech energy and autocorrelation (4 partial sums per lag) */
__attribute__((noinline)) static void enc_lsp_a(c2s_t *d)
{
    struct CODEC2 *c2 = d->c2;
    float *Wn = &d->eSw[0].real, e = 0.0f;       /* the spectrum is no longer needed: work space */
    int i, j, m = c2->m_pitch;
    for (i = 0; i < m; i++) { Wn[i] = c2->Sn[i] * c2->w[i]; e += Wn[i] * Wn[i]; }
    d->e[0] = e;                                 /* 0: the trap below */
    for (j = 0; j <= LPC_ORD; j++) {
        float a0 = 0.0f, a1 = 0.0f, a2 = 0.0f, a3 = 0.0f;
        int nn = m - j;
        for (i = 0; i + 3 < nn; i += 4) {
            a0 += Wn[i] * Wn[i + j]; a1 += Wn[i + 1] * Wn[i + 1 + j];
            a2 += Wn[i + 2] * Wn[i + 2 + j]; a3 += Wn[i + 3] * Wn[i + 3 + j];
        }
        for (; i < nn; i++) a0 += Wn[i] * Wn[i + j];
        d->eR[j] = (a0 + a1) + (a2 + a3);
    }
}
/* Chebyshev series of order 5 (cheb_poly_eva for an order-10 LPC), same summation order */
static inline float cheb5(const float *c, float x)
{
    float t0 = 1.0f, t1 = x, t2 = (2 * x) * t1 - t0, t3 = (2 * x) * t2 - t1, t4 = (2 * x) * t3 - t2, t5 = (2 * x) * t4 - t3;
    float sum = 0.0f;
    sum += c[5] * t0; sum += c[4] * t1; sum += c[3] * t2; sum += c[2] * t3; sum += c[1] * t4; sum += c[0] * t5;
    return sum;
}
/* lpc_to_lsp() for order 10, nb bisections, grid delta (same search) */
static int lpc_to_lsp10(const float *a, float *freq, int nb, float delta)
{
    float P[6], Q[6], psuml, psumr, psumm, xl = 1.0f, xr = 0.0f, xm = 0.0f;
    int i, j, k, roots = 0;
    const int order = LPC_ORD, m = LPC_ORD / 2;
    P[0] = 1.0f; Q[0] = 1.0f;
    for (i = 1; i <= m; i++) {
        P[i] = a[i] + a[order + 1 - i] - P[i - 1];
        Q[i] = a[i] - a[order + 1 - i] + Q[i - 1];
    }
    for (i = 0; i < m; i++) { P[i] = 2 * P[i]; Q[i] = 2 * Q[i]; }
    for (j = 0; j < order; j++) {
        const float *pt = (j % 2) ? Q : P;
        int flag = 1;
        psuml = cheb5(pt, xl);
        while (flag && (xr >= -1.0f)) {
            float temp_psumr, temp_xr;
            xr = xl - delta;
            psumr = cheb5(pt, xr);
            temp_psumr = psumr; temp_xr = xr;
            if (((psumr * psuml) < 0.0f) || (psumr == 0.0f)) {
                roots++;
                for (k = 0; k <= nb; k++) {
                    xm = (xl + xr) / 2;
                    psumm = cheb5(pt, xm);
                    if (psumm * psuml > 0.f) { psuml = psumm; xl = xm; } else { psumr = psumm; xr = xm; }
                }
                freq[j] = xm;
                xl = xm;
                flag = 0;
            } else { psuml = temp_psumr; xl = temp_xr; }
        }
    }
    for (i = 0; i < order; i++) freq[i] = acosf(freq[i]);
    return roots;
}
/* second piece: Levinson-Durbin, energy, 15 Hz bandwidth expansion, LSPs (speech_to_uq_lsps' remainder) */
__attribute__((noinline)) static void enc_lsp_b(c2s_t *d)
{
    float *lsp = &d->lsps[0][0], *ak = &d->ak[0][0], E = 0.0f;
    int i;
    if (d->e[0] == 0.0f) {
        for (i = 0; i < LPC_ORD; i++) lsp[i] = (PI / LPC_ORD) * (float)i;
        d->e[0] = 0.0f;
        return;
    }
    levinson_durbin(d->eR, ak, LPC_ORD);
    for (i = 0; i <= LPC_ORD; i++) E += ak[i] * d->eR[i];
    for (i = 0; i <= LPC_ORD; i++) ak[i] *= powf(0.994, (float)i);
    if (lpc_to_lsp10(ak, lsp, 5, 0.01f) != LPC_ORD)
        for (i = 0; i < LPC_ORD; i++) lsp[i] = (PI / LPC_ORD) * (float)i;
    d->e[0] = E;
}
__attribute__((noinline)) static void enc_pack(c2s_t *d)
{
    struct CODEC2 *c2 = d->c2;
    int lspd_indexes[LPC_ORD], i, w;
    unsigned int nbit = 2;
    pack(d->ebits, &nbit, encode_Wo(&c2->c2const, d->model[0].Wo, WO_BITS), WO_BITS);
    pack(d->ebits, &nbit, encode_energy(d->e[0], E_BITS), E_BITS);
    encode_lspds_scalar(lspd_indexes, &d->lsps[0][0], LPC_ORD);
    for (i = 0; i < LSPD_SCALAR_INDEXES; i++) pack(d->ebits, &nbit, lspd_indexes[i], lspd_bits(i));
    if (d->eqn == C2S_EQ) { d->eqh = (d->eqh + 1) & (C2S_EQ - 1); d->eqn--; d->n_edrop++; }   /* consumer stalled: drop the oldest */
    w = (d->eqh + d->eqn) & (C2S_EQ - 1);
    for (i = 0; i < C2S_FRAME_BYTES; i++) d->eq[w][i] = d->ebits[i];
    d->eqn++; d->n_enc++;
}

/* encoder stages: per 10 ms half 10 pieces, then 3 for the frame */
enum { EK_FFT_A, EK_FFT_B, EK_NLP_PREP, EK_NLP_DFT0, EK_NLP_DFT1, EK_NLP_PICK, EK_REF_C, EK_REF_F, EK_AMPS, EK_VOICE,
       EK_HALF };
#define C2S_ESTAGES (2 * EK_HALF + 3)
int c2s_enc_step(c2s_t *d)
{
    int st = d->est;
    if (!d->enc || st < 0) return 0;
    if (st < 2 * EK_HALF) {
        int h = st / EK_HALF;
        switch (st % EK_HALF) {
        case EK_FFT_A:    enc_fft_a(d, h); break;
        case EK_FFT_B:    enc_fft_b(d); break;
        case EK_NLP_PREP: enc_nlp_prep(d); break;
        case EK_NLP_DFT0: enc_nlp_dft(d, 0, NLP_STAGE_BINS / 2); break;
        case EK_NLP_DFT1: enc_nlp_dft(d, NLP_STAGE_BINS / 2, NLP_STAGE_BINS); break;
        case EK_NLP_PICK: enc_nlp_pick(d); break;
        case EK_REF_C:    enc_refine(d, 0); break;
        case EK_REF_F:    enc_refine(d, 1); break;
        case EK_AMPS:     enc_amps(d); break;
        default:          enc_voicing(d, h);
        }
    } else if (st == 2 * EK_HALF) enc_lsp_a(d);
    else if (st == 2 * EK_HALF + 1) enc_lsp_b(d);
    else { enc_pack(d); d->est = -1; return 1; }
    d->est++;
    return 1;
}

/* stage -> kind for timing reports: 0 fft, 1 nlp, 2 refine, 3 amps + voicing, 4 lsp, 5 pack */
int c2s_enc_stage_kind(int st)
{
    if (st < 0) return -1;
    if (st < 2 * EK_HALF) {
        int j = st % EK_HALF;
        return j <= EK_FFT_B ? 0 : j <= EK_NLP_PICK ? 1 : j <= EK_REF_F ? 2 : 3;
    }
    return st < 2 * EK_HALF + 2 ? 4 : 5;
}

int c2s_enc_stage(const c2s_t *d) { return d->est; }

#ifdef C2S_SELFTEST
/* test: the staged FFT of one 10 ms half vs dft_speech() on the same Sn[]; returns max |diff| / max |X| */
float c2s_selftest_fft(c2s_t *d, const int16_t pcm80[80])
{
    struct CODEC2 *c2 = d->c2;
    static COMP ref[FFT_ENC];
    float mx = 0.0f, md = 0.0f;
    int i;
    for (i = 0; i < 80; i++) d->pcm[160 + i] = pcm80[i];
    enc_fft_a(d, 0); enc_fft_b(d);
    dft_speech(&c2->c2const, c2->fft_fwd_cfg, ref, c2->Sn, c2->w);
    for (i = 0; i <= FFT_ENC / 2; i++) {
        float a = fabsf(ref[i].real) + fabsf(ref[i].imag), e = fabsf(ref[i].real - d->eSw[i].real) + fabsf(ref[i].imag - d->eSw[i].imag);
        if (a > mx) mx = a;
        if (e > md) md = e;
    }
    return md / (mx + 1e-9f);
}
/* test: staged pitch estimate of one 10 ms half (after c2s_selftest_fft) vs nlp() on a second instance */
float c2s_selftest_nlp(c2s_t *d, struct CODEC2 *ref, const int16_t pcm80[80], float *pitch_ref)
{
    int i, n = ref->n_samp, m = ref->m_pitch;
    COMP Sw[FFT_ENC];
    for (i = 0; i < m - n; i++) ref->Sn[i] = ref->Sn[i + n];
    for (i = 0; i < n; i++) ref->Sn[i + m - n] = pcm80[i];
    dft_speech(&ref->c2const, ref->fft_fwd_cfg, Sw, ref->Sn, ref->w);
    nlp(ref->nlp, ref->Sn, n, pitch_ref, Sw, ref->W, &ref->prev_f0_enc);
    enc_nlp_prep(d); enc_nlp_dft(d, 0, NLP_STAGE_BINS / 2); enc_nlp_dft(d, NLP_STAGE_BINS / 2, NLP_STAGE_BINS); enc_nlp_pick(d);
    return d->epitch;
}
#endif

void c2s_enc_frame8k(c2s_t *d, const int16_t pcm[160], uint8_t bits[C2S_FRAME_BYTES])
{
    int k;
    for (k = 0; k < 160; k++) d->pcm[160 + k] = pcm[k];
    d->est = 0;
    while (c2s_enc_step(d) && d->est >= 0) ;
    c2s_enc_pop(d, bits);
}

int c2s_enc_pop(c2s_t *d, uint8_t bits[C2S_FRAME_BYTES])
{
    int i;
    if (!d->eqn) { d->n_eunder++; return 0; }
    for (i = 0; i < C2S_FRAME_BYTES; i++) bits[i] = d->eq[d->eqh][i];
    d->eqh = (d->eqh + 1) & (C2S_EQ - 1); d->eqn--;
    return 1;
}

uint32_t c2s_enc_stat(c2s_t *d, int which)
{
    uint32_t v = which == 0 ? d->n_enc : which == 1 ? d->n_edrop : which == 2 ? d->n_eunder : d->e_peak;
    if (which == 3) d->e_peak = 0;
    return v;
}

int c2s_stage_kind(int st)
{
    int j;
    if (st < 2) return st;
    j = (st - 2) % C2S_HALF_STAGES;
    switch (j) {
    case K_AMP_A: return 2;
    case K_AMP_B: return 3;
    case K_AMP_C0: case K_AMP_C1: return 4;
    case K_AMP_D: return 5;
    case K_PHASE: return 6;
    case K_POST: return 7;
    case K_IDFT0: case K_IDFT1: case K_IDFT2: case K_IDFT3: return 9;
    default: return 8;                               /* bins, overlap-add */
    }
}

int c2s_busy(const c2s_t *d) { return d->qh != d->qt || d->stage != 0 || d->playing; }

uint32_t c2s_stat(const c2s_t *d, int which)
{
    return which == 0 ? d->n_in : which == 1 ? d->n_dec : which == 2 ? d->n_under : d->n_drop;
}

void c2s_reset(c2s_t *d)
{
    struct CODEC2 *c2 = d->c2;
    int i, l;
    d->qh = d->qt = 0; d->stage = 0; d->pw = d->pr = 0; d->playing = 0; d->up_ph = 0;
    for (i = 0; i < C2_UP_TAPS; i++) d->hist[i] = 0;
    /* decoder memories as codec2_create */
    for (i = 0; i < 2 * c2->n_samp; i++) c2->Sn_[i] = 0;
    c2->bg_est = 0.0f; c2->ex_phase = 0.0f;
    for (l = 1; l <= MAX_AMP; l++) c2->prev_model_dec.A[l] = 0.0f;
    c2->prev_model_dec.Wo = TWO_PI / c2->c2const.p_max;
    c2->prev_model_dec.L = PI / c2->prev_model_dec.Wo;
    c2->prev_model_dec.voiced = 0;
    for (i = 0; i < LPC_ORD; i++) c2->prev_lsps_dec[i] = i * PI / (LPC_ORD + 1);
    c2->prev_e_dec = 1;
}

c2s_t *c2s_create(void)
{
    c2s_t *d = &c2s_inst;
    if (!d->c2) d->c2 = codec2_create(CODEC2_MODE_3200);
    if (!d->c2) return 0;
    c2s_reset(d);
    d->n_in = d->n_dec = d->n_under = d->n_drop = 0;
    return d;
}
