// SPDX-License-Identifier: GPL-3.0-or-later

// Personas are found by their name, their id and their type.
// Exits with 0, or with the number of the failed check.
        .arch armv8.5-a+lse

        .macro  call number
        mov     x16, \number
        svc     #0x80
        .endm
        .macro  addr reg, name
        adrp    \reg, \name
        add     \reg, \reg, :lo12:\name
        .endm
        .macro  allocate info
        mov     x0, #1
        mov     x1, #0
        addr    x2, \info
        addr    x3, ids
        mov     x4, #0
        mov     x5, #0
        call    #494
        b.cs    fail
        .endm
        .macro  find number, operation, info, count, first
        mov     x19, \number
        addr    x4, room
        mov     x5, #8
        str     x5, [x4]
        mov     x0, \operation
        mov     x1, #0
        addr    x2, \info
        addr    x3, ids
        str     wzr, [x3]
        mov     x5, #0
        call    #494
        b.cs    fail
        addr    x4, room
        ldr     x5, [x4]
        cmp     x5, \count
        b.ne    fail
        addr    x3, ids
        ldr     w5, [x3]
        cmp     w5, \first
        b.ne    fail
        .endm

        .text
        .globl  _start
_start: mov     x19, #1
        allocate one
        allocate two
        find    #2, #7, by_name, #1, #300
        find    #3, #7, by_id, #1, #300
        find    #4, #7, by_both, #0, #0      // the name of one, the id of the other
        find    #5, #7, by_other_name, #0, #0
        find    #6, #7, any, #2, #200
        find    #7, #9, by_type, #1, #200
        mov     x19, #0
fail:   mov     x0, x19
        call    #1
        brk     #0

        .macro  persona id, type, name:vararg
        .word   2, \id, \type
        .zero   76
9:      .ascii  \name
        .zero   256 - (. - 9b)
        .word   0
        .endm
        .data
        .balign 16
one:    persona 200, 6, "first"
two:    persona 300, 5, "second"
by_name:        persona -1, 0, "second"
by_id:          persona 300, 0, ""
by_both:        persona 200, 0, "second"
by_other_name:  persona -1, 0, "secon"
any:            persona -1, 0, ""
by_type:        persona 0, 6, ""
        .balign 8
room:   .quad   0
ids:    .zero   32
