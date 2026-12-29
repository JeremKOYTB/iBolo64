// SPDX-License-Identifier: GPL-3.0-or-later

// Shared memory stays shared across fork(), and ulocks in it wake the other process.
// Exits with 0, or with the number of the failed check. The child fails with 100+.
        .arch armv8.5-a+lse

        .equ    TURNS, 200

        .macro  ulock_wait_while value  // sleeps while [x20] is \value
1:      ldar    w2, [x20]
        cmp     w2, \value
        b.ne    2f
        mov     x0, #3                  // compare and wait, shared
        mov     x1, x20
        mov     x3, #0
        mov     x16, #515
        svc     #0x80
        b.cs    fail
        b       1b
2:
        .endm
        .macro  store_and_wake value
        mov     w9, \value
        stlr    w9, [x20]
        mov     x0, #3
        mov     x1, x20
        mov     x2, #0
        mov     x16, #516
        svc     #0x80                   // ENOENT when the other is not asleep yet
        .endm

        .text
        .globl  _start
_start:
        mov     x0, #0
        ldr     x1, =0x14000            // five pages
        mov     x2, #3
        mov     x3, #0x1001             // MAP_ANON | MAP_SHARED
        mov     x4, #-1
        mov     x5, #0
        mov     x16, #197
        svc     #0x80
        mov     x19, #1
        b.cs    fail
        mov     x20, x0
        mov     x9, #0x11
        str     x9, [x20, #8]
        add     x21, x20, #16, lsl #12  // the last page
        mov     x9, #0x55
        str     x9, [x21]

        // Unmap pages 1 to 3; both ends keep their contents and stay shared.
        add     x0, x20, #0x4000
        mov     x1, #0xc000
        mov     x16, #73                // munmap
        svc     #0x80
        mov     x19, #2
        b.cs    fail
        mov     x19, #3
        ldr     x9, [x20, #8]
        cmp     x9, #0x11
        b.ne    fail
        ldr     x9, [x21]
        cmp     x9, #0x55
        b.ne    fail

        // Private memory fits into the hole, over the unused range's edges.
        add     x0, x20, #0x8000
        mov     x1, #0x4000
        mov     x2, #3
        mov     x3, #0x1012             // MAP_ANON | MAP_PRIVATE | MAP_FIXED
        mov     x4, #-1
        mov     x5, #0
        mov     x16, #197
        svc     #0x80
        mov     x19, #4
        b.cs    fail
        str     x19, [x0]

        mov     x22, #TURNS
        mov     x16, #2                 // fork
        svc     #0x80
        mov     x19, #5
        b.cs    fail
        cbnz    x1, child

        mov     x23, x0
parent_turn:
        mov     x19, #6
        store_and_wake #1
        ulock_wait_while #1
        subs    x22, x22, #1
        b.ne    parent_turn

        sub     sp, sp, #16
        mov     x0, x23
        mov     x1, sp
        mov     x2, #0
        mov     x3, #0
        mov     x16, #7                 // wait4
        svc     #0x80
        mov     x19, #7
        b.cs    fail
        ldr     w9, [sp]
        cbnz    w9, child_failed
        mov     x19, #8
        ldr     x9, [x21]
        cmp     x9, #(0x55 + TURNS)
        b.ne    fail
        mov     x19, #9                 // the child's private store must not show
        add     x9, x20, #8, lsl #12
        ldr     x9, [x9]
        cmp     x9, #4
        b.ne    fail
        mov     x19, #0
        b       fail
child_failed:
        lsr     w19, w9, #8
fail:   mov     x0, x19
        mov     x16, #1
        svc     #0x80
        brk     #0

child:
        mov     x19, #101
        add     x9, x20, #8, lsl #12
        str     x19, [x9]
child_turn:
        ulock_wait_while #0
        ldr     x9, [x21]
        add     x9, x9, #1
        str     x9, [x21]
        store_and_wake #0
        subs    x22, x22, #1
        b.ne    child_turn
        mov     x19, #0
        b       fail
