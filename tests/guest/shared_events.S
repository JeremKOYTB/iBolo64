// SPDX-License-Identifier: GPL-3.0-or-later

// Waits until /dev/fsevents tells of a new file in the folder shared with Windows (tests/cli.ps1).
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

        .text
        .globl  _start
_start: mov     x19, #1                 // a watcher of new files only
        addr    x0, name
        mov     x1, #0
        call    #5
        b.cs    fail
        addr    x2, clone
        addr    x1, kinds
        str     x1, [x2]
        addr    x1, descriptor
        str     x1, [x2, #16]
        movz    x1, #0x7301
        movk    x1, #0x8018, lsl #16
        call    #54
        b.cs    fail
        addr    x0, descriptor
        ldrsw   x20, [x0]

        mov     x19, #2                 // FSEVENTS_WANT_COMPACT_EVENTS
        mov     x0, x20
        movz    x1, #0x7365
        movk    x1, #0x2000, lsl #16
        mov     x2, #0
        call    #54
        b.cs    fail

        mov     x19, #3
        mov     x0, x20
        addr    x1, buffer
        mov     x2, #4096
        call    #3
        b.cs    fail
        mov     x21, x0

        mov     x19, #4                 // FSE_CREATE_FILE and the path
        addr    x1, buffer
        ldr     w0, [x1]
        cbnz    w0, fail
        ldrh    w0, [x1, #8]
        cmp     w0, #2
        b.ne    fail
        ldrh    w22, [x1, #10]          // with its zero
        add     x3, x1, #12
        add     x4, x3, x22
        ldurb   w0, [x4, #-1]
        cbnz    w0, fail
        addr    x2, start
1:      ldrb    w5, [x2], #1
        cbz     w5, 2f
        ldrb    w6, [x3], #1
        cmp     w5, w6
        b.ne    fail
        b       1b

2:      mov     x19, #5                 // what file it is, the time, the end
        ldr     w0, [x4]
        movz    w1, #12
        movk    w1, #24, lsl #16
        cmp     w0, w1
        b.ne    fail
        ldur    x0, [x4, #4]
        cbz     x0, fail
        ldr     w0, [x4, #28]
        movz    w1, #5
        movk    w1, #8, lsl #16
        cmp     w0, w1
        b.ne    fail
        ldrh    w0, [x4, #40]
        mov     w1, #0xb33f
        cmp     w0, w1
        b.ne    fail
        add     x22, x22, #54
        cmp     x21, x22
        b.ne    fail
        mov     x19, #0
fail:   mov     x0, x19
        call    #1
        brk     #0

        .data
name:   .asciz  "/dev/fsevents"
start:  .asciz  "/private/var/mobile/Containers/Shared/AppGroup/5D6D3A3E/File Provider Storage/Windows/"
kinds:  .byte   1
        .zero   15
        .balign 8
clone:  .quad   0
        .word   16, 100
        .quad   0
descriptor: .word -1
        .bss
        .balign 16
buffer: .zero   4096