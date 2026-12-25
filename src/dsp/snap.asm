; Diagnostic build only (make dsp DSPSNAP=1): the DSP's entry point 0x11800000 branches here (dsp_patch.py --entry).
; When the DSP starts over by itself (the stock block counter 0x11820810 is not 0 yet: the ARM's load at power-on
; leaves it 0) this keeps what the start-up code is about to clear, then goes on at 0x11800008.
; Record at SNAP (above the TX encoder's state, link.cmd HIENC: not loaded, so it survives a restart of the radio):
;   +000 A0..A31, +080 B0..B31, +100 CSR IER IFR ISTP IRP NRP AMR TSR ITSR NTSR EFR IERR SSR ILC,
;   +180 magic "SNAP", +184 count, +188 the block counter, +200 the 4 KB around SP (from SP - 0x800)
; Copies in the unused end of DDRFREE (gone after a restart of the radio):
;   0xC208B000 L2 0x11820000..0x11833FFF, 0xC209F000 the top 2 KB of d74_stack, 0xC209F800 .l2bss (0x1183EF80, 256 bytes)
; Tool: tools/dspsnap.py
        .ref    d74_stack_top
        .global d74_snap
SNAP    .set    0xC20C6800
        .sect   ".l2snap"
d74_snap:
        dint
        mvc     .S2     B0, GPLYA               ; two registers to work with
        mvc     .S2     B1, RILC
        mvkl    .S2     0x11820810, B0
        mvkh    .S2     0x11820810, B0
        ldw     .D2T2   *B0, B1
        nop     4
 [!B1]  b       .S2     snap_out                ; power-on
        nop     5
        mvkl    .S2     SNAP, B0
        mvkh    .S2     SNAP, B0
        stdw    .D2T1   A1:A0, *+B0(0)
        stdw    .D2T1   A3:A2, *+B0(8)
        stdw    .D2T1   A5:A4, *+B0(16)
        stdw    .D2T1   A7:A6, *+B0(24)
        stdw    .D2T1   A9:A8, *+B0(32)
        stdw    .D2T1   A11:A10, *+B0(40)
        stdw    .D2T1   A13:A12, *+B0(48)
        stdw    .D2T1   A15:A14, *+B0(56)
        stdw    .D2T1   A17:A16, *+B0(64)
        stdw    .D2T1   A19:A18, *+B0(72)
        stdw    .D2T1   A21:A20, *+B0(80)
        stdw    .D2T1   A23:A22, *+B0(88)
        stdw    .D2T1   A25:A24, *+B0(96)
        stdw    .D2T1   A27:A26, *+B0(104)
        stdw    .D2T1   A29:A28, *+B0(112)
        stdw    .D2T1   A31:A30, *+B0(120)
        stdw    .D2T2   B3:B2, *+B0(136)
        stdw    .D2T2   B5:B4, *+B0(144)
        stdw    .D2T2   B7:B6, *+B0(152)
        stdw    .D2T2   B9:B8, *+B0(160)
        stdw    .D2T2   B11:B10, *+B0(168)
        stdw    .D2T2   B13:B12, *+B0(176)
        stdw    .D2T2   B15:B14, *+B0(184)
        stdw    .D2T2   B17:B16, *+B0(192)
        stdw    .D2T2   B19:B18, *+B0(200)
        stdw    .D2T2   B21:B20, *+B0(208)
        stdw    .D2T2   B23:B22, *+B0(216)
        stdw    .D2T2   B25:B24, *+B0(224)
        stdw    .D2T2   B27:B26, *+B0(232)
        stdw    .D2T2   B29:B28, *+B0(240)
        stdw    .D2T2   B31:B30, *+B0(248)
        mv      .L2     B1, B9                  ; the block counter
        mvk     .S2     128, B2
        add     .L2     B0, B2, B8
        mvc     .S2     GPLYA, B2
        stw     .D2T2   B2, *+B8(0)             ; B0
        mvc     .S2     RILC, B2
        stw     .D2T2   B2, *+B8(4)             ; B1
        mvk     .S2     256, B2
        add     .L2     B0, B2, B8
        mvc     .S2     CSR, B2
        stw     .D2T2   B2, *+B8(0)
        mvc     .S2     IER, B2
        stw     .D2T2   B2, *+B8(4)
        mvc     .S2     IFR, B2
        stw     .D2T2   B2, *+B8(8)
        mvc     .S2     ISTP, B2
        stw     .D2T2   B2, *+B8(12)
        mvc     .S2     IRP, B2
        stw     .D2T2   B2, *+B8(16)
        mvc     .S2     NRP, B2
        stw     .D2T2   B2, *+B8(20)
        mvc     .S2     AMR, B2
        stw     .D2T2   B2, *+B8(24)
        mvc     .S2     TSR, B2
        stw     .D2T2   B2, *+B8(28)
        mvc     .S2     ITSR, B2
        stw     .D2T2   B2, *+B8(32)
        mvc     .S2     NTSR, B2
        stw     .D2T2   B2, *+B8(36)
        mvc     .S2     EFR, B2
        stw     .D2T2   B2, *+B8(40)
        mvc     .S2     IERR, B2
        stw     .D2T2   B2, *+B8(44)
        mvc     .S2     SSR, B2
        stw     .D2T2   B2, *+B8(48)
        mvc     .S2     ILC, B2
        stw     .D2T2   B2, *+B8(52)
        zero    .L2     B2
        mvc     .S2     B2, AMR                 ; linear addressing from here on
        nop     1
        mvk     .S2     384, B2
        add     .L2     B0, B2, B8
        ldw     .D2T2   *+B8(0), B5             ; magic
        ldw     .D2T2   *+B8(4), B6             ; count
        mvkl    .S2     0x50414E53, B4          ; "SNAP"
        mvkh    .S2     0x50414E53, B4
        nop     3
        cmpeq   .L2     B4, B5, B1
 [!B1]  zero    .L2     B6
        add     .L2     1, B6, B6
        stw     .D2T2   B4, *+B8(0)
        stw     .D2T2   B6, *+B8(4)
        stw     .D2T2   B9, *+B8(8)

        ; the stack around SP, if SP points into L2 or our DDR stacks
        mvk     .S2     512, B2
        add     .L2     B0, B2, B5              ; to
        extu    .S2     B15, 0, 20, B6
        mvk     .S2     0x118, B4
        cmpeq   .L2     B4, B6, B1
        extu    .S2     B15, 0, 16, B6
        mvkl    .S2     0xC20B, B4
        mvkh    .S2     0x0000C20B, B4
        cmpeq   .L2     B4, B6, B2
        or      .L2     B1, B2, B1
 [!B1]  b       .S2     snap_l2
        nop     5
        clr     .S2     B15, 0, 1, B4
        addk    .S2     -2048, B4               ; from
        mvk     .S2     1024, B6                ; words
        callp   .S2     snap_copy, B3
snap_l2:
        mvkl    .S2     0x11820000, B4
        mvkh    .S2     0x11820000, B4
        mvkl    .S2     0xC208B000, B5
        mvkh    .S2     0xC208B000, B5
        mvk     .S2     0x5000, B6
        callp   .S2     snap_copy, B3
        mvkl    .S2     d74_stack_top, B4
        mvkh    .S2     d74_stack_top, B4
        addk    .S2     -2048, B4
        mvkl    .S2     0xC209F000, B5
        mvkh    .S2     0xC209F000, B5
        mvk     .S2     512, B6
        callp   .S2     snap_copy, B3
        mvkl    .S2     0x1183EF80, B4
        mvkh    .S2     0x1183EF80, B4
        mvkl    .S2     0xC209F800, B5
        mvkh    .S2     0xC209F800, B5
        mvk     .S2     64, B6
        callp   .S2     snap_copy, B3
        mvkl    .S2     SNAP, B4                ; the registers: written back too
        mvkh    .S2     SNAP, B4
        mv      .L2     B4, B5
        mvk     .S2     128, B6
        callp   .S2     snap_copy, B3
snap_out:
        mvkl    .S2     0x11800008, B1          ; what the branch at the entry replaced: B0 = 0, IER = 0
        mvkh    .S2     0x11800008, B1
        b       .S2     B1
        zero    .L2     B0
        mvc     .S2     B0, IER
        nop     3

; copy B6 words from B4 to B5, then write the cache back (L2WBAR / L2WWC, L1D included)
snap_copy:
        mv      .L2     B5, B7
        mv      .L2     B6, B8
        mv      .L2     B6, B0
snap_loop:
        ldw     .D2T2   *B4++, B2
        sub     .L2     B0, 1, B0
        nop     3
        stw     .D2T2   B2, *B5++
 [B0]   b       .S2     snap_loop
        nop     5
        mvkl    .S2     0x01844000, B4
        mvkh    .S2     0x01844000, B4
        stw     .D2T2   B7, *+B4(0)
        stw     .D2T2   B8, *+B4(4)
        mvkl    .S2     100000, B0
        mvkh    .S2     100000, B0
snap_wb:
        ldw     .D2T2   *+B4(4), B1
        sub     .L2     B0, 1, B0
        nop     3
 [!B0]  zero    .L2     B1                      ; never wait for ever
 [B1]   b       .S2     snap_wb
        nop     5
        b       .S2     B3
        nop     5
