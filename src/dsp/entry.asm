; Entry stubs (TI assembler, build.sh).
        .ref    d74_process, d74_stack_top, d74_txstack_top, orig_feeder, d74_txmod_c, d74_txmod_dv_c
; TH-D74 DSP patch entry: replaces the stock USB feeder call sites.
; In:  A4 = feeder ring descriptor, B4 = 24 x s16 source samples, B3 = return address.
; Switches to a private stack (the firmware's stack size is unknown and the
; vocoder needs ~2 KB of locals), calls d74_process(ring, src) -> A4 = samples
; to feed, restores the original stack and tail-jumps to the stock feeder
; 0x11815420 with A4 = ring, B4 = samples (it returns straight to our caller).
        .text
        .global d74_hook
        .global d74_old_sp
d74_hook:
        mvkl    .S1     d74_old_sp, A1
        mvkh    .S1     d74_old_sp, A1
        stw     .D1T2   B15, *A1                ; save firmware SP
        mvkl    .S2     d74_stack_top - 16, B5  ; not into B15 directly: an interrupt between the two
        mvkh    .S2     d74_stack_top - 16, B5  ; would push on half an address
        mv      .L2     B5, B15                 ; frame: [SP+4]=B3, [SP+8]=A4
        stw     .D2T2   B3, *+B15(4)
        stw     .D2T1   A4, *+B15(8)
        callp   .S2     d74_process, B3         ; A4 = ring, B4 = src  ->  A4 = out
        mv      .L2X    A4, B4                  ; samples to feed
        ldw     .D2T1   *+B15(8), A4            ; ring
        ldw     .D2T2   *+B15(4), B3            ; original return address
        mvkl    .S1     d74_old_sp, A1
        mvkh    .S1     d74_old_sp, A1
        ldw     .D1T2   *A1, B15                ; back to the firmware stack
        nop     4
        b       .S2     orig_feeder
        nop     5

d74_old_sp      .usect  ".l2bss", 8, 8

; DMR TX: replaces the TX dispatcher's CALLP to the analog FM chain 0x118067c0
; (A4 = obj, B4 = out int16[24], A6 = in, B6 = flag, B3 = return).
; Runs d74_txmod_c(obj, out, in, flag) on a private stack; it calls the stock chain itself.
        .text
        .global d74_txmod
d74_txmod:
        mvkl    .S1     d74_tx_old_sp, A1
        mvkh    .S1     d74_tx_old_sp, A1
        stw     .D1T2   B15, *A1
        mvkl    .S2     d74_txstack_top - 16, B5  ; not into B15 directly: an interrupt between the two
        mvkh    .S2     d74_txstack_top - 16, B5  ; would push on half an address
        mv      .L2     B5, B15                 ; frame: [SP+4]=B3
        stw     .D2T2   B3, *+B15(4)
        mvkl    .S2     d74_txmod_c, B5         ; C code lives in DDR: out of CALLP range
        mvkh    .S2     d74_txmod_c, B5
        mvkl    .S2     txmod_ret, B3
        mvkh    .S2     txmod_ret, B3
        b       .S2     B5
        nop     5
txmod_ret:
        ldw     .D2T2   *+B15(4), B3
        mvkl    .S1     d74_tx_old_sp, A1
        mvkh    .S1     d74_tx_old_sp, A1
        ldw     .D1T2   *A1, B15
        nop     4
        b       .S2     B3
        nop     5

; DV: same, replaces the CALLP to the D-STAR generator 0x1180d620 (A4 obj, B4 out, A6 in)
        .text
        .global d74_txmod_dv
d74_txmod_dv:
        mvkl    .S1     d74_tx_old_sp, A1
        mvkh    .S1     d74_tx_old_sp, A1
        stw     .D1T2   B15, *A1
        mvkl    .S2     d74_txstack_top - 16, B5  ; not into B15 directly: an interrupt between the two
        mvkh    .S2     d74_txstack_top - 16, B5  ; would push on half an address
        mv      .L2     B5, B15                 ; frame: [SP+4]=B3
        stw     .D2T2   B3, *+B15(4)
        mvkl    .S2     d74_txmod_dv_c, B5         ; C code lives in DDR: out of CALLP range
        mvkh    .S2     d74_txmod_dv_c, B5
        mvkl    .S2     txmod_dv_ret, B3
        mvkh    .S2     txmod_dv_ret, B3
        b       .S2     B5
        nop     5
txmod_dv_ret:
        ldw     .D2T2   *+B15(4), B3
        mvkl    .S1     d74_tx_old_sp, A1
        mvkh    .S1     d74_tx_old_sp, A1
        ldw     .D1T2   *A1, B15
        nop     4
        b       .S2     B3
        nop     5

d74_tx_old_sp   .usect  ".l2bss", 8, 8

; Band AF gate: replaces the mixer's (0x118047c0) calls to the AF-open getters 0x1181D780 (band A, at 0x1180481c) and
; 0x1181D7A0 (band B, at 0x11804858). Those return the ARM's flag (byte 0x1182088D / E) in A4; 0 makes the mixer zero
; the band's 16 kHz AF input (0x11820F50 / 0x11820F70, 8 floats, rebuilt by the receiver every block) before it
; weights it with the band's balance gain, filters it and applies the volume. Our decoded voice goes in there, so the
; stock mixes it with the other band, applies balance, volume and beeps.
; af_inj (hook.c fills it in d74_process, for the next block): state[b] 2 = copy buf[b] in and return 1 while the stock
; flag is set (else 0), 1 = return 0 (our mode, no voice: the band is silent), anything else = the stock flag.
; The stock caller keeps registers live across these calls (A1, B28): everything but A4 is preserved here, on no
; stack (A0-A3 saved in af_inj).
        .text
        .global af_gate_a
        .global af_gate_b
        .global af_inj
af_gate_a:
        mvkl    .S1     af_inj, A4
        mvkh    .S1     af_inj, A4
        stw     .D1T1   A0, *+A4(72)
        stw     .D1T1   A1, *+A4(76)
        stw     .D1T1   A2, *+A4(80)
        stw     .D1T1   A3, *+A4(84)
        b       .S1     af_gate_common
        mvk     .S1     0, A2
        nop     4
af_gate_b:
        mvkl    .S1     af_inj, A4
        mvkh    .S1     af_inj, A4
        stw     .D1T1   A0, *+A4(72)
        stw     .D1T1   A1, *+A4(76)
        stw     .D1T1   A2, *+A4(80)
        stw     .D1T1   A3, *+A4(84)
        b       .S1     af_gate_common
        mvk     .S1     1, A2
        nop     4
af_gate_common:                                 ; A4 = af_inj, A2 = band
        ldw     .D1T1   *+A4[A2], A1            ; state[band]
        mvkl    .S1     0x1182088D, A3          ; the stock flag
        mvkh    .S1     0x1182088D, A3
        add     .L1     A3, A2, A3
        ldbu    .D1T1   *A3, A3
        nop     4
        cmpeq   .L1     2, A1, A0
 [A0]   b       .S1     af_st2
        nop     5
        cmpeq   .L1     1, A1, A0
 [A0]   mvk     .S1     0, A3                   ; state 1: return 0
        b       .S1     af_ret                  ; else: the stock flag
        nop     5
af_st2:                                         ; our voice, but only while the stock has the band's AF open: the audio
        mv      .L1     A3, A0                  ; task keeps it shut during the amp's power-up and power-down, so voice
 [!A0]  b       .S1     af_ret                  ; fed then crackles in the speaker (A3 = 0: return 0, band silent)
        nop     5
af_copy:
        shl     .S1     A2, 5, A0               ; band * 32 bytes
        add     .L1     A4, A0, A1
        addk    .S1     8, A1                   ; src = buf[band]
        mvkl    .S1     0x11820F50, A3
        mvkh    .S1     0x11820F50, A3
        add     .L1     A3, A0, A3              ; dst = 0x11820F50 / 0x11820F70
        ldw     .D1T1   *+A1(0), A0
        nop     4
        stw     .D1T1   A0, *+A3(0)
        ldw     .D1T1   *+A1(4), A0
        nop     4
        stw     .D1T1   A0, *+A3(4)
        ldw     .D1T1   *+A1(8), A0
        nop     4
        stw     .D1T1   A0, *+A3(8)
        ldw     .D1T1   *+A1(12), A0
        nop     4
        stw     .D1T1   A0, *+A3(12)
        ldw     .D1T1   *+A1(16), A0
        nop     4
        stw     .D1T1   A0, *+A3(16)
        ldw     .D1T1   *+A1(20), A0
        nop     4
        stw     .D1T1   A0, *+A3(20)
        ldw     .D1T1   *+A1(24), A0
        nop     4
        stw     .D1T1   A0, *+A3(24)
        ldw     .D1T1   *+A1(28), A0
        nop     4
        stw     .D1T1   A0, *+A3(28)
        mvk     .S1     1, A3
af_ret:                                         ; A3 = the result
        stw     .D1T1   A3, *+A4(88)
        ldw     .D1T1   *+A4(72), A0
        ldw     .D1T1   *+A4(76), A1
        ldw     .D1T1   *+A4(80), A2
        ldw     .D1T1   *+A4(84), A3
        ldw     .D1T1   *+A4(88), A4
        b       .S2     B3
        nop     5

af_inj          .usect  ".l2bss", 96, 8         ; u32 state[2], float buf[2][8], save[6]
