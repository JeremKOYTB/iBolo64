// SPDX-License-Identifier: GPL-3.0-or-later

// Vouchers: one to a persona, carried by messages to those who ask for them.
// Exits with 0, or with the number of the failed check.
        .arch armv8.5-a+lse

        .macro  call number
        mov     x16, \number
        svc     #0x80
        .endm
        .macro  check number            // names the check that the next branches to fail belong to
        mov     x19, \number
        .endm
        .macro  addr reg, name
        adrp    \reg, \name
        add     \reg, \reg, :lo12:\name
        .endm
        .macro  create                  // host_create_mach_voucher
        call    #-29
        addr    x1, recipe
        mov     x2, #24
        addr    x3, word
        call    #-70
        cbnz    w0, fail
        addr    x3, word
        ldr     w0, [x3]
        cbz     w0, fail
        .endm
        .macro  message voucher, options // to the port w20 and back, with a copy of the voucher
        addr    x0, header
        movz    w1, #21                 // MAKE_SEND_ONCE
        movk    w1, #19, lsl #16        // COPY_SEND
        mov     w2, #24
        stp     w1, w2, [x0]
        stp     w20, wzr, [x0, #8]
        mov     w1, #7
        stp     \voucher, w1, [x0, #16]
        mov     x1, \options
        mov     x2, #24
        mov     x3, #256
        mov     x4, x20
        mov     x5, #0
        mov     x6, #0
        call    #-31
        .endm

        .text
        .globl  _start
_start: check   #1                      // mach_reply_port
        call    #-26
        cbz     w0, fail
        mov     w20, w0

        check   #2                      // the same content, the same voucher; another, another
        create
        mov     w21, w0
        create
        cmp     w0, w21
        b.ne    fail
        addr    x1, recipe
        mov     w2, #200
        str     w2, [x1, #16]
        create
        mov     w22, w0
        cmp     w22, w21
        b.eq    fail
        addr    x1, recipe
        mov     w2, #610                // the caller's own persona: it has none
        str     w2, [x1, #4]
        create
        mov     w23, w0
        cmp     w23, w21
        b.eq    fail

        check   #3                      // received: MACH_RCV_VOUCHER
        message w23, #0x803
        cbnz    w0, fail
        addr    x0, header
        ldr     w1, [x0]
        ubfx    w1, w1, #16, #5
        cmp     w1, #17
        b.ne    fail
        ldr     w1, [x0, #16]
        cmp     w1, w23
        b.ne    fail
        check   #4                      // who is in no system persona does not act as another
        message w22, #0x803
        cbnz    w0, fail
        addr    x0, header
        ldr     w1, [x0, #16]
        cmp     w1, w23
        b.ne    fail

        check   #5                      // not asked for
        message w21, #3
        cbnz    w0, fail
        addr    x0, header
        ldr     w1, [x0]
        ubfx    w1, w1, #16, #5
        cbnz    w1, fail
        ldr     w1, [x0, #16]
        cbnz    w1, fail

        check   #6                      // a port that is no voucher: MACH_SEND_INVALID_VOUCHER
        message w20, #1
        movz    w1, #5
        movk    w1, #0x1000, lsl #16
        cmp     w0, w1
        b.ne    fail

        check   #7                      // it has no user data
        mov     w0, w21
        mov     x1, #7
        addr    x2, header
        addr    x3, word
        mov     w4, #64
        str     w4, [x3]
        call    #-72
        cbnz    w0, fail
        addr    x3, word
        ldr     w0, [x3]
        cbnz    w0, fail
        check   #0
fail:   mov     x0, x19
        call    #1
        brk     #0

        .data
        .balign 16
recipe: .word   3, 611, 0, 8            // the bank's attribute, of persona 1000
        .word   1000, 0
word:   .word   0
        .bss
        .balign 16
header: .zero   256
