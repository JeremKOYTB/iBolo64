// SPDX-License-Identifier: GPL-3.0-or-later

// Self-checking guest program. Exits with 0, or with the number of the failed check.
        .arch armv8.5-a+pauth+lse+rcpc+fp16

        .macro check number, register, value
        mov     x19, #\number
        ldr     x9, =\value
        cmp     \register, x9
        b.ne    fail
        .endm

        .macro  condition code
        cmp     x21, x22
        cset    x23, \code
        cmp     x21, x22
        b.\code 1f
        cbnz    x23, fail
        b       2f
1:      cbz     x23, fail
2:
        .endm
        .macro  compare a, b
        ldr     x21, =\a
        ldr     x22, =\b
        .irp    code, eq, ne, cs, cc, mi, pl, vs, vc, hi, ls, ge, lt, gt, le
        condition \code
        .endr
        .endm

        .text
        .globl  _start
_start:
        // 1: argc on the initial stack
        ldr     x1, [sp, #8]
        check   1, x1, 1

        // 2: arithmetic and a loop
        mov     x0, #0
        mov     x1, #100
1:      add     x0, x0, x1
        subs    x1, x1, #1
        b.ne    1b
        check   2, x0, 5050

        // 3: exclusive load and store
        adrp    x20, cell
        add     x20, x20, :lo12:cell
        mov     x0, #41
        str     x0, [x20]
2:      ldaxr   x1, [x20]
        add     x1, x1, #1
        stlxr   w2, x1, [x20]
        cbnz    w2, 2b
        ldr     x1, [x20]
        check   3, x1, 42

        // 4-5: LDADD returns the old value and stores the sum
        mov     x0, #8
        ldaddal x0, x1, [x20]
        check   4, x1, 42
        ldr     x1, [x20]
        check   5, x1, 50

        // 6-7: SWP, and byte-sized LDSET leaving the other bytes alone
        ldr     x0, =0x1122334455667700
        swpal   x0, x1, [x20]
        check   6, x1, 50
        mov     w0, #0x0f
        ldsetb  w0, w1, [x20]
        ldr     x1, [x20]
        check   7, x1, 0x112233445566770f

        // 8-9: CAS, matching and not
        ldr     x0, =0x112233445566770f
        mov     x1, #7
        casal   x0, x1, [x20]
        ldr     x1, [x20]
        check   8, x1, 7
        mov     x0, #1
        mov     x1, #9
        casal   x0, x1, [x20]
        check   9, x0, 7

        // 10: CASP
        mov     x0, #7
        mov     x1, #0
        mov     x2, #21
        mov     x3, #22
        str     xzr, [x20, #8]
        caspal  x0, x1, x2, x3, [x20]
        ldp     x4, x5, [x20]
        add     x4, x4, x5
        check   10, x4, 43

        // 11: LDAPR
        ldapr   x1, [x20]
        check   11, x1, 21

        // 12: signed return address and an authenticated return
        mov     x0, #5
        bl      signed_function
        check   12, x0, 6

        // 13: authenticated indirect call
        adr     x8, plain_function
        mov     x9, #0x1234
        pacia   x8, x9
        mov     x0, #10
        blraa   x8, x9
        check   13, x0, 20

        // 14: authenticated load with writeback
        mov     x10, x20
        ldraa   x1, [x10, #8]!
        sub     x10, x10, x20
        add     x1, x1, x10
        check   14, x1, 30

        // 15: JavaScript conversion wraps modulo 2^32
        ldr     x0, =0x41F0000000500000        // 4294967301.0
        fmov    d0, x0
        fjcvtzs w1, d0
        check   15, x1, 5

        // 16: vector add
        movi    v0.4s, #3
        movi    v1.4s, #4
        add     v2.4s, v0.4s, v1.4s
        addv    s3, v2.4s
        fmov    w1, s3
        check   16, x1, 28

        // 17: failed call sets carry and returns the errno
        mov     x0, #99
        mov     x1, x20
        mov     x2, #1
        mov     x16, #4
        svc     #0x80
        mov     x19, #17
        b.cc    fail
        check   17, x0, 9

        // 18: a bad pointer is EFAULT
        mov     x0, #1
        mov     x1, #64
        mov     x2, #1
        mov     x16, #4
        svc     #0x80
        mov     x19, #18
        b.cc    fail
        check   18, x0, 14

        // 19: anonymous mmap gives usable memory
        mov     x0, #0
        mov     x1, #0x8000
        mov     x2, #3
        mov     x3, #0x1002
        mov     x4, #-1
        mov     x5, #0
        mov     x16, #197
        svc     #0x80
        mov     x19, #19
        b.cs    fail
        mov     x21, x0
        mov     x1, #77
        str     x1, [x21, #0x7ff8]
        ldr     x2, [x21, #0x7ff8]
        check   19, x2, 77

        // 20: mach_absolute_time does not go backwards
        mov     x16, #-3
        svc     #0x80
        mov     x22, x0
        mov     x16, #-3
        svc     #0x80
        mov     x19, #20
        cbz     x0, fail
        cmp     x0, x22
        b.lo    fail

        // 21: the thread pointer set by the platform call is TPIDRRO_EL0
        mov     x0, x21
        mov     x3, #2
        mov     x16, #0x80000000
        svc     #0x80
        mrs     x1, tpidrro_el0
        mov     x19, #21
        cmp     x1, x21
        b.ne    fail

        // Indirect write: number in x0, arguments from x1
        mov     x0, #4
        mov     x1, #1
        adr     x2, message
        mov     x3, #message_end - message
        mov     x16, #0
        svc     #0x80
        mov     x19, #22
        b.cs    fail

        // 23-25: the top byte of an address is a tag
        movk    x20, #0x8000, lsl #48
        mov     x0, #5
        str     x0, [x20]
        ldaxr   x1, [x20]
        check   23, x1, 5
        mov     x1, #6
        stlxr   w2, x1, [x20]
        mov     x19, #24
        cbnz    w2, fail
        mov     x0, #1
        ldaddal x0, x1, [x20]
        check   24, x1, 6
        and     x20, x20, #0x00FFFFFFFFFFFFFF
        ldr     x1, [x20]
        check   25, x1, 7

        // 26-31: half-precision numbers, 1.5 and 2.25
        mov     w1, #0x3E00
        mov     w2, #0x4080
        fmov    h0, w1
        fmov    h1, w2
        fadd    h2, h0, h1
        fmov    w1, h2
        check   26, x1, 0x4380
        fmul    h2, h0, h1
        fmov    w1, h2
        check   27, x1, 0x42C0
        fcmp    h0, h1
        cset    x1, mi
        check   28, x1, 1
        fcvtns  w1, h0
        check   29, x1, 2
        fmadd   h2, h0, h1, h0
        fmov    w1, h2
        check   30, x1, 0x44E0
        mov     w1, #-7
        scvtf   h2, w1
        fmov    w1, h2
        check   31, x1, 0xC700
        // 32-39: vectors of them
        movi    v0.8h, #0x3E, lsl #8            // 1.5
        fmov    v1.8h, #2.0
        fmul    v2.8h, v0.8h, v1.8h
        umov    w1, v2.h[7]
        check   32, x1, 0x4200
        fcmgt   v2.4h, v1.4h, v0.4h
        fmov    x1, d2
        check   33, x1, 0xFFFFFFFFFFFFFFFF
        faddp   v2.8h, v0.8h, v1.8h
        fmov    x1, d2
        check   34, x1, 0x4200420042004200
        umov    w1, v2.h[4]
        check   35, x1, 0x4400
        mov     v1.h[2], w1
        fmaxv   h2, v1.8h
        fmov    w1, h2
        check   36, x1, 0x4400
        fcvtas  v2.4h, v0.4h
        fmov    x1, d2
        check   37, x1, 0x0002000200020002
        fmla    v2.4h, v0.4h, v1.h[2]           // 2 tiny units + 1.5 * 4
        fmov    x1, d2
        check   38, x1, 0x4600460046004600
        frecpe  v2.4h, v1.4h                    // of 2, 2, 4, 2
        fmov    x1, d2
        check   39, x1, 0x37FC33FC37FC37FC
        // 40: the physical and the virtual counter are one
        mov     x19, #40
        mrs     x1, CNTPCT_EL0
        mrs     x2, CNTVCT_EL0
        mrs     x3, S3_3_C14_C0_5               // CNTPCTSS_EL0
        mrs     x4, S3_3_C14_C0_6               // CNTVCTSS_EL0
        cbz     x1, fail
        cmp     x2, x1
        b.lo    fail
        cmp     x3, x2
        b.lo    fail
        cmp     x4, x3
        b.lo    fail
        // 41-44: LDCLR, LDEOR, a CAS of two bytes, and SWP without a wish for the old value
        ldr     x0, =0x00FF00FF00FF00FF
        str     x0, [x20]
        mov     x0, #0xF0
        ldclral x0, x1, [x20]
        check   41, x1, 0x00FF00FF00FF00FF
        mov     x0, #0xFF00
        ldeor   x0, x1, [x20]
        check   42, x1, 0x00FF00FF00FF000F
        mov     w0, #0xFF0F
        mov     w1, #0x1234
        cash    w0, w1, [x20]
        ldr     x1, [x20]
        check   43, x1, 0x00FF00FF00FF1234
        mov     x0, #3
        swp     x0, xzr, [x20]
        ldr     x1, [x20]
        check   44, x1, 3
        // 45-46: LDAPR, STLUR and LDAPURSB
        ldapr   x1, [x20]
        check   45, x1, 3
        mov     w0, #0x80
        stlurb  w0, [x20, #1]
        ldapursb x1, [x20, #1]
        check   46, x1, 0xFFFFFFFFFFFFFF80
        // 47: PACGA gives the same for the same
        mov     x0, #1234
        mov     x2, #99
        pacga   x1, x0, x2
        pacga   x3, x0, x2
        mov     x19, #47
        cmp     x1, x3
        b.ne    fail
        // 48-49: a branch right after the comparison goes as the condition says
        mov     x19, #48
        compare 1, 2
        compare 2, 1
        compare 1, 1
        compare -1, 1
        compare 0x8000000000000000, 1
        compare 0x7FFFFFFFFFFFFFFF, -1
        mov     x19, #49
        mov     x0, #0x10
        tbz     x0, #4, fail
        tbnz    x0, #5, fail
        cbz     x0, fail
        cbnz    xzr, fail
        // 50: halves of registers
        mov     x0, #-1
        add     w1, w0, #0
        add     x2, x1, #1
        check   50, x2, 0x100000000
        ldr     x1, =0x500000003
        add     w2, w1, w1
        check   50, x2, 6
        // 51: calls deeper than the processor's memory of them
        mov     x0, #300
        mov     x1, #0
        bl      deep
        check   51, x1, 300
        mov     x19, #0
fail:
        mov     x0, x19
        mov     x16, #1
        svc     #0x80
        brk     #0

signed_function:
        pacibsp
        stp     x29, x30, [sp, #-16]!
        add     x0, x0, #1
        ldp     x29, x30, [sp], #16
        retab

deep:
        cbz     x0, 1f
        stp     x29, x30, [sp, #-16]!
        sub     x0, x0, #1
        bl      deep
        add     x1, x1, #1
        ldp     x29, x30, [sp], #16
1:      ret

plain_function:
        add     x0, x0, x0
        ret

message:
        .ascii  "hello from arm64\n"
message_end:
        .balign 4
        .ltorg

        .data
        .balign 16
cell:   .quad   0, 0
