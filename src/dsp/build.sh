#!/bin/sh
# DSP patch build with TI's C6000 code generation tools (Makefile `image` runs this in docker, the tools are Linux
# binaries): every C file by cl6x, entry.asm by its assembler, one link by lnk6x (link.cmd; it adds the far-call
# trampolines where a call crosses between L2 and DDR). /ti = the code generation tools, /src = src/.
#   sh build.sh "<extra -D flags>"        -> /src/dsp/build/d74_hook.elf (+ .map, asm/ with the compiler listings)
set -e
EXTRA=$(printf '%s' "$1" | tr -d "'")   # (the top Makefile's DSP_FLAGS come single-quoted; no value has a space)
O=/src/dsp/build
rm -rf $O && mkdir -p $O/asm
CL=/ti/bin/cl6x
# TI CGT v8.5 (8.5.0.LTS) only: the code is laid out and checked for it (L1P, B14); other versions schedule and
# lay out differently (7.4.4, measured 2026-12-22: 1.5x the TX blocks over 100k cycles)
$CL -version 2>&1 | grep -q " v8\.5\." || {
    echo "ERROR: cl6x is not v8.5 ($($CL -version 2>&1 | head -1)); TI CGT 8.5.0.LTS expected"; exit 1; }
# --mem_model:data=far, const=far: no B14-relative data (B14 is the stock firmware's data-page pointer).
# --fp_mode=relaxed: float math in float. No --interrupt_threshold: =1000 cost the TX encoder's kernels up to 1.7x
# (kern_float's fit loop ii 12 -> 20; TX frames missed and crackled, ti7/ti8 2026-12-21); without it (ti4, GCC
# before) no interrupt latency problem was seen.
# -mw: software-pipelining report in the kept listings (asm/). -pdse225: a call to an undeclared function is an error
COMMON="-mv6740 --abi=eabi -o3 --mem_model:data=far --mem_model:const=far --fp_mode=relaxed \
 --gen_func_subsections=on --symdebug:none -mw --display_error_number -pdse225 -pds=1173"
TIINC="-I/ti/include"   # last: our math.h / string.h (vocoder/dsp_sys, codec2/c2_sys) must win over TI's
MAIN="$COMMON -I/src -I/src/vocoder -I/src/codec2 -I/src/vocoder/xombe/include -DDMR_XCODE=1 \
 -DXOMBE_HAVE_DSTAR=0 $EXTRA"
# xombe (MIT): the AMBE+2 decoder and the TX encoder without its D-STAR parts, tone detector and closed-loop search;
# XOMBE_FMATH_POLY: exp2/log2/sincos as inline polynomials (dsp/fmath.h)
XO="$COMMON -I/src/vocoder/dsp_sys -I/src/vocoder/xombe/include -I/src/vocoder/xombe/src -DXOMBE_HAVE_DSTAR=0 \
 -DXOMBE_ENC_NO_TONES -DXOMBE_ENC_NO_CLOSED -DXOMBE_FMATH_POLY -DDMR_XCODE=1 $EXTRA"
# Codec2 (vendored subset, LGPL-2.1), kept close to upstream: its warnings for code the embedded build compiles away
# (feature-dump fwrite, break after return, unused locals, no final newline) are switched off
C2="$COMMON -pds=1 -pds=112 -pds=176 -pds=179 -pds=552 -I/src/codec2/c2_sys -I/src/codec2 -I/src/vocoder \
 -DCODEC2_MODE_EN_DEFAULT=0 -DCODEC2_MODE_3200_EN=1 -D__EMBEDDED__ -DC2_ARENA_BYTES=31232 -DDMR_XCODE=1 $EXTRA"

cc() {   # flags, source, object name
    $CL $1 $TIINC --asm_directory=$O/asm --output_file=$O/$3.obj -c $2 || { echo "FAILED: $2"; exit 1; }
}
for f in dsp/hook dmr_rx dmr_tx ysf_rx ysf_tx golay24 nxdn_rx nxdn_tx k5 m17 m17_rx m17_tx p25_rx p25_tx \
         vocoder/voc vocoder/agc vocoder/mini_libc vocoder/imbe vocoder/imbe_tab vocoder/imbe_enc; do
    cc "$MAIN" /src/$f.c $(basename $f)
done
# pocsag_rx at -o2: at -o3 cl6x used B14 as a scratch register in bch_tables
cc "$(echo "$MAIN" | sed 's/-o3/-o2/')" /src/pocsag_rx.c pocsag_rx
cc "$MAIN" /src/pocsag_tx.c pocsag_tx
for f in common/bits common/params common/tone_table common/version common/voicing dec/conceal dec/decoder \
         dec/model dec/dkern_float dec/enhance dec/smooth dec/synth_tone dec/synth_unvoiced dec/synth_voiced \
         dsp/biquad dsp/lcg fec/golay fec/interleave fec/pn fec/stats tables/dsp_tables tables/tables \
         enc/ambe2_enc enc/analysis enc/comfort enc/encoder enc/frontend enc/kern_float enc/ns enc/pitch enc/quant \
         enc/stepped enc/vad enc/voicing_metric; do
    cc "$XO" /src/vocoder/xombe/src/$f.c xo_$(echo $f | tr / _)
done
# the encoder's 1024-point FFT on TI DSPLIB's DSPF_sp_fftSPxSP, the window's sines on TI MATHLIB (vocoder/ti, BSD)
cc "$XO -DXOMBE_TI_FFT=DSPF_sp_fftSPxSP -I/src/vocoder/ti" /src/vocoder/xombe/src/dsp/fft.c xo_dsp_fft
cc "$XO -DXOMBE_TI_MATH -I/src/vocoder/ti/mathlib" /src/vocoder/xombe/src/dsp/window.c xo_dsp_window
cc "$XO" /src/vocoder/xe.c xe
cc "$XO -I/src/vocoder/ti" /src/vocoder/ti/fft512_tw.c fft512_tw
cc "$COMMON" /src/vocoder/ti/dsplib/DSPF_sp_fftSPxSP.s dsplib_fft
for f in codec2 quantise lsp interp phase sine nlp postfilter lpc kiss_fft kiss_fftr codec2_fft codebookd pack c2s \
         c2_alloc; do
    cc "$C2" /src/codec2/$f.c c2_$f
done
$CL -mv6740 --abi=eabi --output_file=$O/entry.obj -c /src/dsp/entry.asm
SNAP=
case "$EXTRA" in *DSPSNAP*) $CL -mv6740 --abi=eabi --output_file=$O/snap.obj -c /src/dsp/snap.asm; SNAP=--retain=d74_snap;; esac
cd $O
# the CALLP targets are reached only through dsp_patch.py's redirects: kept with --retain. d74_hook as the entry
# point (#10063: not _c_int00, on purpose: nothing of TI's start-up code is linked)
$CL -mv6740 --abi=eabi -z --display_error_number --ram_model --entry_point=d74_hook --diag_suppress=10063 \
    --stack_size=0 --heap_size=0 --map_file=d74_hook.map \
    --retain=d74_hook --retain=d74_txpack --retain=dstar_dec_a --retain=hr_hdr_w --retain=hr_end_w \
    --retain=hr_loss_w --retain=af_gate_a --retain=af_gate_b --retain=d74_txmod --retain=d74_txmod_dv $SNAP \
    --warn_sections -o d74_hook.elf *.obj /src/dsp/link.cmd /ti/lib/rts6740_elf.lib
# B14 (the stock firmware's data-page pointer, which its interrupt handlers use) must not change while interrupts
# are on. cl6x 8.x borrows it inside DINT .. RINT, as TI's manual allows: saved, used, restored. Checked: no
# instruction outside such a region writes B14 (destination = the last operand; a store or a read is fine).
/ti/bin/dis6x d74_hook.elf > asm/d74_hook.dis
awk '{ ops = $NF } ops ~ /(^|[,:])[Bb]14$/ && !off { print; bad = 1 }
     / DINT( |$)/ { off = 1 } / RINT( |$)/ { off = 0 } END { exit bad }' asm/d74_hook.dis > asm/b14.txt || {
    echo "ERROR: B14 written with interrupts on:"; head asm/b14.txt; exit 1; }
# B15 (SP) must be a valid stack at every instruction: interrupts push on it. Loading it with MVK + MVKH leaves half an
# address in it for a moment; an interrupt just there crashed the DSP (it started over alone, 2026-12-25). Build the
# address in another register and copy it with one MV.
awk '{ ops = $NF } /MVK/ && ops ~ /,[Bb]15$/ { print; bad = 1 } END { exit bad }' asm/d74_hook.dis > asm/b15.txt || {
    echo "ERROR: SP loaded in two steps:"; head asm/b15.txt; exit 1; }
grep -E " __l2_end| __ddr_end|^ *L2FREE|^ *DDRFREE" d74_hook.map | head -4
