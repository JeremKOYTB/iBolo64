// SPDX-License-Identifier: GPL-3.0-or-later

// Vector instructions that src/cpu/vector_fallback.cpp runs. Exits with 0, or with the number of the failed check.
        .arch armv8.5-a+rdma+fp16+fp16fml+i8mm+flagm

        .macro  set register, low, high
        ldr     x9, =\low
        ldr     x10, =\high
        mov     v\register\().d[0], x9
        mov     v\register\().d[1], x10
        .endm
        // The whole of v2
        .macro  check number, low, high
        mov     x19, #\number
        mov     x11, v2.d[0]
        mov     x12, v2.d[1]
        ldr     x9, =\low
        cmp     x11, x9
        b.ne    fail
        ldr     x9, =\high
        cmp     x12, x9
        b.ne    fail
        .endm
        // FPSR.QC, which is cleared
        .macro  saturated number, expected
        mov     x19, #\number
        mrs     x9, fpsr
        ubfx    x9, x9, #27, #1
        cmp     x9, #\expected
        b.ne    fail
        msr     fpsr, xzr
        .endm

        .text
        .globl  _start
_start:
        msr     fpsr, xzr
        // 1-9: SQRSHL and UQRSHL. The words 5, -5, 0x40000000, -1 by -1, -1, 1, 0
        set     0, 0xFFFFFFFB00000005, 0xFFFFFFFF40000000
        set     1, 0xFFFFFFFFFFFFFFFF, 0x0000000000000001
        sqrshl  v2.4s, v0.4s, v1.4s
        check   1, 0xFFFFFFFE00000003, 0xFFFFFFFF7FFFFFFF
        saturated 2, 1
        uqrshl  v2.4s, v0.4s, v1.4s
        check   3, 0x7FFFFFFE00000003, 0xFFFFFFFF80000000
        saturated 4, 0
        // The register that gives and takes; only the lowest byte of a lane is a shift. Bytes, half a vector
        set     2, 0x807F01FF10204081, 0xFFFFFFFFFFFFFFFF
        set     1, 0x01F8FF0903010200, 0
        sqrshl  v2.8b, v2.8b, v1.8b
        check   5, 0x80000180 << 32 | 0x7F407F81, 0
        saturated 6, 1
        set     0, 0x8000000000000000, 0xFFFFFFFFFFFFFFFF
        set     1, 0x00000000000000C0, 0x00000000000000BF       // by -64 and -65
        uqrshl  v2.2d, v0.2d, v1.2d
        check   7, 1, 0
        sqrshl  v2.2d, v0.2d, v1.2d
        check   8, 0, 0
        set     1, 0x0000000000000040, 0
        sqrshl  d2, d0, d1
        check   9, 0x8000000000000000, 0
        saturated 10, 1
        set     0, 0x00000000000000FF, 0
        set     1, 0x0000000000000001, 0
        uqrshl  b2, b0, b1
        check   11, 0xFF, 0
        saturated 12, 1

        // 13-17: SQRDMLAH and SQRDMLSH
        set     0, 0x4000400040008000, 0
        set     1, 0x40002000C0008000, 0
        set     2, 0x0001000100017FFF, 0xFFFFFFFFFFFFFFFF
        sqrdmlah v2.4h, v0.4h, v1.4h
        check   13, 0x20011001E0017FFF, 0
        saturated 14, 1
        sqrdmlsh v2.4h, v0.4h, v1.h[3]
        check   15, 0x0001F001C0017FFF, 0
        saturated 16, 1
        set     0, 0x40000000, 0
        set     1, 0, 0x4000000000000000
        set     2, 1, 0
        sqrdmlah s2, s0, v1.s[3]
        check   17, 0x20000001, 0

        // 18-23: SQDMLAL, SQDMLSL and SQDMULL
        msr     fpsr, xzr
        set     0, 0x0000000000000003, 0x8000000200030004
        set     1, 0x0000000000000005, 0x8000000300040005
        set     2, 0x0000000100000001, 0x0000000100000001
        sqdmlal2 v2.4s, v0.8h, v1.8h
        check   18, 0x0000001900000029, 0x7FFFFFFF0000000D
        saturated 19, 1
        set     2, 100, 0
        sqdmlsl s2, h0, h1
        check   20, 70, 0
        sqdmlal d2, s0, v1.s[0]
        check   21, 100, 0
        sqdmull d2, s0, s1
        check   22, 30, 0
        sqdmlsl v2.2d, v0.2s, v1.s[0]
        check   23, 0, 0

        // 24-27: narrowing of a scalar
        set     0, 0xFFFFFFFFFFFFFF7F, 0
        sqrshrn b2, h0, #1
        check   24, 0xC0, 0
        sqrshrun h2, s0, #4
        check   25, 0, 0
        saturated 26, 1
        uqrshrn s2, d0, #32
        check   27, 0xFFFFFFFF, 0

        // 28-32: products of bytes
        set     0, 0x0101010101010101, 0xFFFFFFFFFFFFFFFF
        set     1, 0x0202020202020202, 0xFEFEFEFEFEFEFEFE
        movi    v2.4s, #1
        smmla   v2.4s, v0.16b, v1.16b
        check   28, 0xFFFFFFF100000011, 0x00000011FFFFFFF1
        movi    v2.4s, #1
        ummla   v2.4s, v0.16b, v1.16b
        check   29, 0x000007F100000011, 0x0007E81100000FF1
        movi    v2.4s, #1
        usmmla  v2.4s, v0.16b, v1.16b
        check   30, 0xFFFFFFF100000011, 0xFFFFF01100000FF1
        movi    v2.4s, #1
        usdot   v2.4s, v0.16b, v1.16b
        check   31, 0x0000000900000009, 0xFFFFF809FFFFF809
        movi    v2.4s, #1
        sudot   v2.4s, v0.16b, v1.4b[3]
        check   32, 0x000003F9000003F9, 0xFFFFFC09FFFFFC09

        // 33-36: half-precision products, 1.5 * 2 and 1.5 * -2, to 1
        set     0, 0x3E003E003E003E00, 0x3E003E003E003E00
        set     1, 0x4000400040004000, 0xC000C000C000C000
        fmov    v2.4s, #1.0
        fmlal   v2.4s, v0.4h, v1.4h
        check   33, 0x4080000040800000, 0x4080000040800000
        fmov    v2.4s, #1.0
        fmlal2  v2.4s, v0.4h, v1.4h
        check   34, 0xC0000000C0000000, 0xC0000000C0000000
        fmov    v2.4s, #1.0
        fmlsl   v2.2s, v0.2h, v1.h[7]
        check   35, 0x4080000040800000, 0
        fmov    v2.4s, #1.0
        fmlsl2  v2.4s, v0.4h, v1.4h
        check   36, 0x4080000040800000, 0x4080000040800000

        // 37-41: rounding to what fits an integer: 2.5, -2.5, 2^31, -0.25
        set     0, 0xC020000040200000, 0xBE8000004F000000
        frint32z v2.4s, v0.4s
        check   37, 0xC000000040000000, 0x80000000CF000000
        frint32x v2.4s, v0.4s
        check   38, 0xC000000040000000, 0x80000000CF000000
        frint64z v2.4s, v0.4s
        check   39, 0xC000000040000000, 0x800000004F000000
        fmov    d0, #2.5
        frint64x d2, d0
        check   40, 0x4000000000000000, 0
        fmov    s0, #-3.5
        frint32z s2, s0
        check   41, 0xC0400000, 0

        // 42-43: SETF8 and SETF16 leave C alone
        mov     x19, #42
        cmp     xzr, xzr
        mov     w0, #0x80
        setf8   w0
        mrs     x1, nzcv
        ldr     x2, =0xB0000000
        cmp     x1, x2
        b.ne    fail
        mov     x19, #43
        cmp     xzr, xzr
        mov     w0, #0x30000
        setf16  w0
        mrs     x1, nzcv
        ldr     x2, =0x70000000
        cmp     x1, x2
        b.ne    fail
        sb

        // 44-46: more of SQRSHL and UQRSHL: all sizes of lanes, and shifts as far as they go
        msr     fpsr, xzr
        set     0, 0xFFFF010080007FFF, 0x80007FFF0001FFFF
        set     1, 0x00F1000700F000FF, 0x0080007F0010000F
        sqrshl  v2.8h, v0.8h, v1.8h
        check   44, 0x00007FFF00004000, 0x00007FFF7FFF8000
        uqrshl  v2.8h, v0.8h, v1.8h
        check   45, 0x0002800000014000, 0x0000FFFFFFFFFFFF
        set     1, 0xFFFFFFFFFFFFFF81, 0x000000000000007F
        sqrshl  v2.2d, v0.2d, v1.2d
        check   46, 0, 0x8000000000000000
        saturated 47, 1

        mov     x19, #0
fail:
        mov     x0, x19
        mov     x16, #1
        svc     #0x80
        brk     #0
        .ltorg
