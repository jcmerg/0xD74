/* TH-D74 DSP patch layout for TI's lnk6x (build.sh). lnk6x adds far-call trampolines where a call crosses between
   L2 and DDR.
 *  L2FREE  0x11834000-0x1183FFFF : verified unused L2 SRAM (fast) -> entry, hook, RX front ends, the vocoders'
 *          per-sample loops, the float division
 *  DDRFREE 0xC2026000-0xC209FFDF : unused tail of the DSP image window (loaded at boot) -> vocoder, codecs, tables
 *  HIFREE  0xC20B8000-0xC20BFFFF : DDR above the image window, never written by stock code (2026-12-13: the whole
 *          0xC20A0000-0xC20C7FFF still held its power-up content after hours of use, no stock pointers into
 *          0xC20A0000-0xC20BFFFF in the ARM or DSP image) -> the two stacks only (no load, no zeroing needed).
 *  HIBSS   0xC20B0000-0xC20B7FFF : same window -> the Codec2 arena (c2_alloc.c zeroes what it hands out), AGC state.
 *  HIRX    0xC20A0000-0xC20AFFFF : same window, not loaded or zeroed -> state whose init clears or fills it in full
 *          before any use (all from init_all): the DMR/YSF/NXDN/M17/P25/POCSAG receivers, the Golay and BCH tables.
 *  HIENC   0xC20C0000-0xC20C7FFF : the rest of that window (same evidence; 2026-12-21: no MVK/MVKH pair in the stock
 *          DSP code and no ARM literal points into it) -> the direct TX encoder's state, cleared by xe_init at each
 *          key-up before use. */
MEMORY
{
  L2FREE  (RWX) : origin = 0x11834000, length = 0x0000C000
  DDRFREE (RWX) : origin = 0xC2026000, length = 0x00079FE0
  HIRX    (RW)  : origin = 0xC20A0000, length = 0x00010000
  HIBSS   (RW)  : origin = 0xC20B0000, length = 0x00008000
  HIFREE  (RW)  : origin = 0xC20B8000, length = 0x00008000
  HIENC   (RW)  : origin = 0xC20C0000, length = 0x00008000
}

orig_feeder = 0x11815420;
#ifndef TI_KEYPAD
#define TI_KEYPAD 0x20
#endif

SECTIONS
{
  .l2text :
  {
    entry.obj(.text)
    hook.obj(.text)
    dmr_rx.obj(.text)
    *(.l2text)
    /* xombe's per-sample loops (FFTs, voiced grains, output high-pass) and the biggest RX synthesis / FEC functions */
    *(.text:xombe__irfft) *(.text:xombe__rfft) *(.text:xombe__dk_add_grain)
    *(.text:xombe__dk_wavetable) *(.text:xombe__synth_voiced_a)
    *(.text:xombe__synth_voiced_b) *(.text:xombe__phases) *(.text:xombe__dk_unvoiced_inv)
    *(.text:xombe__spectral_shape_ts)
    *(.text:xombe__enhance_a) *(.text:xombe__enhance_b) *(.text:xombe__golay23_decode)
    mini_libc.obj(.text:__c6xabi_divf)
    /* the start of an AMBE+2 frame (parameters, both halves' sets) and the unvoiced synthesis: straight code run once per
       frame or half, which waits for DDR on every line - the decoder's most expensive steps (2026-12-25: 61k / 56k cycles) */
    *(.text:xombe__dec_start_frame) *(.text:decode_normal) *(.text:xombe__dec_play) *(.text:first_half_voice_after_voice) *(.text:harmonic_interp)
    *(.text:xombe__dec_set_from_params) *(.text:xombe__smooth) *(.text:xombe__dequant) *(.text:xombe__assemble) *(.text:xombe__harmonic_lerp) *(.text:xombe__clamp_amp)
    *(.text:xombe__L_from_f0) *(.text:xombe__pred_store_voice) *(.text:xombe__f3_first_half) *(.text:xombe__count_voiced)
    *(.text:xombe__unpack49) *(.text:xombe__get_fields) *(.text:xombe__frame_class)
    *(.text:xombe__synth_unvoiced_a) *(.text:xombe__synth_unvoiced_b) *(.text:noise_segment) *(.text:round_half_up) *(.text:xombe__harmonic_voicing) *(.text:harm_voicing)
  } > L2FREE
  .l2rodata : { dmr_rx.obj(.const) } > L2FREE
  .l2snap   : { *(.l2snap) } > L2FREE        /* diagnostic build only (snap.asm) */
  .l2bss    : { *(.l2bss) } > L2FREE, type = NOLOAD, RUN_END(__l2_end)

  /* the TX encoder's caller -> callee pairs that run in a loop, side by side: together far below the 32 KB of the
     direct-mapped L1P, so they can never evict each other, whatever the compiler makes of the rest (a pair that met
     modulo 32 KB ran 1.4x to 3x slower, 2026-12-22; tools/l1p_check.py lists the calls that still share lines) */
  .ddrtext   : { *(.text:xombe__pitch_errors_part) *(.text:xombe__kern_error_at) *(.text:xombe__pitch_refine_part)
                 *(.text:xombe__voicing_metric_part) *(.text:xombe__kern_line_fit) *(.text:window_value)
                 *(.text:xe_step) *(.text:xombe__es_step)
                 *(.text:codec2_decode_3200) *(.text:apply_lpc_correction) *(.text:decode_lspds_scalar)
                 *(.text:enc_pack) *(.text:lspd_bits) *(.text:speech_to_uq_lsps) *(.text:m_powf)
                 *(.ddrtext)
                 *(.text)
                 *(.pgtext) } > DDRFREE      /* POCSAG TX: last, so it does not move the rest */
  .ddrrodata : { *(.const) *(.switch) } > DDRFREE
  .ddrdata   : { *(.fardata) } > DDRFREE
  .cinit     : { } > DDRFREE                /* empty (--ram_model: the image holds the initial values) */
  /* TI_KEYPAD: shifts the variables (so the constants loading their addresses) when an image clashes with the
     programming keys */
  .ddrbss    : { . += TI_KEYPAD; *(.ddrbss) *(.far) } > DDRFREE, type = NOLOAD, RUN_END(__ddr_end)
  .hirx      : { *(.hirx) } > HIRX, type = NOLOAD
  .hibss     : { *(.hibss) } > HIBSS, type = NOLOAD
  .histack   : { *(.histack) } > HIFREE, type = NOLOAD
  .hienc     : { *(.hienc) } > HIENC, type = NOLOAD
}

d74_stack_top = d74_stack + 0x4000;
d74_txstack_top = d74_txstack + 0x4000;
