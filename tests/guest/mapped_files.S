// SPDX-License-Identifier: GPL-3.0-or-later

// Shared mappings of a file that becomes longer and shorter, as databases use them.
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
        .macro  resize size             // ftruncate
        mov     x0, x20
        mov     x1, \size
        call    #201
        b.cs    fail
        .endm
        .macro  expect_at offset, value // in the mapping
        ldr     w0, [x21, \offset]
        cmp     w0, \value
        b.ne    fail
        .endm
        .macro  expect_in_file offset, value
        mov     x0, x20
        addr    x1, word
        mov     x2, #4
        mov     x3, \offset
        call    #153
        b.cs    fail
        cmp     x0, #4
        b.ne    fail
        addr    x1, word
        ldr     w0, [x1]
        cmp     w0, \value
        b.ne    fail
        .endm
        .macro  put offset, value       // in the mapping
        mov     w0, \value
        str     w0, [x21, \offset]
        .endm

        .text
        .globl  _start
_start: check   #1                      // open(O_RDWR | O_CREAT | O_TRUNC)
        addr    x0, name
        mov     x1, #0x602
        mov     x2, #0x180
        call    #5
        b.cs    fail
        mov     x20, x0

        check   #2                      // more is mapped than there is
        resize  #0x4000
        mov     x0, #0
        mov     x1, #0x10000
        mov     x2, #3
        mov     x3, #1
        mov     x4, x20
        mov     x5, #0
        call    #197
        b.cs    fail
        mov     x21, x0
        put     #0, #11
        expect_in_file #0, #11

        check   #3                      // emptied and made longer: zeros, and it is still the file
        resize  #0
        resize  #0xC000
        expect_at #0, #0
        put     #0, #12
        mov     x22, #0x8000
        put     x22, #13
        expect_in_file #0, #12
        expect_in_file #0x8000, #13

        check   #4                      // written past the end
        addr    x1, word
        mov     w0, #14
        str     w0, [x1]
        mov     x0, x20
        mov     x2, #4
        mov     x3, #0xC000
        call    #154
        b.cs    fail
        mov     x22, #0xC000
        expect_at x22, #14
        mov     w0, #15
        str     w0, [x21, x22]
        expect_in_file #0xC000, #15

        check   #5                      // shorter: the start stays, the rest is zero when it is back
        resize  #0x1000
        expect_at #0, #12
        resize  #0x10000
        expect_at #0, #12
        mov     x22, #0x8000
        expect_at x22, #0
        put     x22, #16
        expect_in_file #0x8000, #16

        check   #6                      // part of it unmapped: the parts left follow the file too
        add     x0, x21, #0x4000
        mov     x1, #0x4000
        call    #73
        b.cs    fail
        resize  #0
        resize  #0x10000
        mov     x22, #0x8000
        expect_at x22, #0
        put     x22, #17
        put     #0, #18
        expect_in_file #0x8000, #17
        expect_in_file #0, #18

        check   #7                      // O_TRUNC, by another descriptor
        addr    x0, name
        mov     x1, #0x402
        call    #5
        b.cs    fail
        resize  #0x4000
        expect_at #0, #0
        put     #0, #19
        expect_in_file #0, #19

        check   #8                      // an empty file is mapped before it has anything
        resize  #0
        mov     x0, #0
        mov     x1, #0x4000
        mov     x2, #3
        mov     x3, #1
        mov     x4, x20
        mov     x5, #0
        call    #197
        b.cs    fail
        mov     x21, x0
        resize  #0x4000
        put     #0, #20
        expect_in_file #0, #20
        check   #0
fail:   mov     x0, x19
        call    #1
        brk     #0

        .data
name:   .asciz  "/mapped"
        .balign 4
word:   .word   0
