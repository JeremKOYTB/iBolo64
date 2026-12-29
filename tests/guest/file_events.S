// SPDX-License-Identifier: GPL-3.0-or-later

// /dev/fsevents: a watcher can be made, tells its last event, and waits instead of ending.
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
        .macro  control fd, low, high, argument
        mov     x0, \fd
        mov     x1, \low
        movk    x1, \high, lsl #16
        addr    x2, \argument
        call    #54
        .endm

        .text
        .globl  _start
_start: check   #1                      // open(O_RDONLY)
        addr    x0, name
        mov     x1, #0
        call    #5
        b.cs    fail
        mov     x20, x0

        check   #2                      // the device itself has no last event
        control x20, #0x7367, #0x4008, last
        b.cc    fail
        cmp     x0, #25
        b.ne    fail

        check   #3                      // FSEVENTS_CLONE
        addr    x0, descriptor
        addr    x1, clone
        str     x0, [x1, #16]
        addr    x0, kinds
        str     x0, [x1]
        control x20, #0x7301, #0x8018, clone
        b.cs    fail
        addr    x0, descriptor
        ldrsw   x21, [x0]
        cmp     x21, x20
        b.le    fail
        mov     x0, x20                 // the watcher outlives it
        call    #6
        b.cs    fail

        check   #4                      // FSEVENTS_GET_CURRENT_ID
        control x21, #0x7367, #0x4008, last
        b.cs    fail
        addr    x0, last
        ldr     x0, [x0]
        cbnz    x0, fail

        check   #5                      // poll() sees nothing
        addr    x0, poll
        str     w21, [x0]
        mov     x1, #1
        mov     x2, #50
        call    #230
        b.cs    fail
        cbnz    x0, fail

        check   #6                      // read() would wait
        control x21, #0x667e, #0x8004, on
        b.cs    fail
        mov     x0, x21
        addr    x1, last
        mov     x2, #8
        call    #3
        b.cc    fail
        cmp     x0, #35
        b.ne    fail
        check   #0
fail:   mov     x0, x19
        call    #1
        brk     #0

        .data
name:   .asciz  "/dev/fsevents"
        .balign 8
clone:  .quad   0
        .word   16, 100
        .quad   0
last:   .quad   -1
kinds:  .fill   16, 1, 1
        .balign 4
descriptor: .word -1
on:     .word   1
poll:   .word   -1
        .hword  1, 0