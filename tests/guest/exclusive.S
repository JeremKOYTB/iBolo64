// SPDX-License-Identifier: GPL-3.0-or-later

// An exclusive store fails if another thread stored in between, also if the old value is back.
// Then threads take nodes from a lock-free list and put them back, and none gets lost.
// Exits with 0, or with the number of the failed check. Threads fail with 100+.
        .arch armv8.5-a+lse

        .equ    THREADS, 8
        .equ    NODES, 16
        .equ    ROUNDS, 200000
        .equ    TSD, 0xe0
        .equ    SELF, 24                // the thread port's slot in the TSD

        .text
        .globl  _start
_start:
        adrp    x20, shared
        add     x20, x20, :lo12:shared

        adrp    x0, thread_start
        add     x0, x0, :lo12:thread_start
        mov     x1, #0
        mov     x2, #0x1000
        adrp    x3, registration
        add     x3, x3, :lo12:registration
        mov     x4, #56
        mov     x5, #0
        mov     x16, #366               // bsdthread_register
        svc     #0x80
        mov     x19, #1
        b.cs    fail

        // One register: the other thread writes 1, then 0 again
        adr     x22, change
        mov     x23, #0
        bl      create
        add     x11, x20, #64
        ldaxr   x9, [x11]
        mov     w10, #1
        stlr    w10, [x20]
1:      ldar    w10, [x20]
        cmp     w10, #2
        b.ne    1b
        mov     x10, #5
        stlxr   w12, x10, [x11]
        mov     x19, #2
        cbz     w12, fail
        mov     x19, #3
        ldr     x10, [x11]
        cbnz    x10, fail
        mov     x19, #4
2:      ldaxr   x9, [x11]               // and alone it succeeds
        stlxr   w12, x9, [x11]
        cbnz    w12, 2b

        // Two registers
        add     x11, x20, #128
        ldaxp   x9, x13, [x11]
        mov     w10, #3
        stlr    w10, [x20]
3:      ldar    w10, [x20]
        cmp     w10, #4
        b.ne    3b
        mov     x10, #5
        stlxp   w12, x10, x10, [x11]
        mov     x19, #5
        cbz     w12, fail
        mov     x19, #6
        ldr     x10, [x11]
        cbnz    x10, fail

        // The list
        adrp    x9, nodes
        add     x9, x9, :lo12:nodes
        mov     x10, #0
        mov     x12, #NODES
4:      str     x10, [x9]
        mov     x10, x9
        add     x9, x9, #64
        subs    x12, x12, #1
        b.ne    4b
        str     x10, [x20, #192]
        mov     w10, #0
        stlr    w10, [x20]
        mov     x21, #0
5:      adr     x22, juggle
        mov     x23, x21
        bl      create
        add     x21, x21, #1
        cmp     x21, #THREADS
        b.ne    5b
wait:   ldar    w2, [x20]
        cmp     w2, #THREADS
        b.eq    done
        mov     x0, #1
        mov     x1, x20
        mov     x3, #0
        mov     x16, #515               // ulock_wait
        svc     #0x80
        mov     x19, #7
        b.cs    fail
        b       wait
done:
        ldr     x9, [x20, #192]
        mov     x10, #0
6:      cbz     x9, 7f
        add     x10, x10, #1
        mov     x19, #8                 // a ring
        cmp     x10, #NODES
        b.hi    fail
        ldr     x9, [x9]
        b       6b
7:      mov     x19, #9                 // lost nodes
        cmp     x10, #NODES
        b.ne    fail
        mov     x19, #0
fail:   mov     x0, x19
        mov     x16, #1
        svc     #0x80
        brk     #0

// Starts a thread at x22 with x23
create: mov     x0, #0
        mov     x1, #0x8000
        mov     x2, #3
        mov     x3, #0x1002
        mov     x4, #-1
        mov     x5, #0
        mov     x16, #197               // mmap: stack below, pthread above
        svc     #0x80
        mov     x19, #10
        b.cs    fail
        add     x3, x0, #0x4000
        mov     x2, x3
        mov     x0, x22
        mov     x1, x23
        movz    w4, #0x0100, lsl #16    // PTHREAD_START_CUSTOM
        mov     x16, #360               // bsdthread_create
        svc     #0x80
        mov     x19, #11
        b.cs    fail
        ret

// x0 pthread, x1 port, x2 function, x3 argument, x4 stack, x5 flags
thread_start:
        br      x2

change: adrp    x20, shared
        add     x20, x20, :lo12:shared
        add     x11, x20, #64
1:      ldar    w10, [x20]
        cmp     w10, #1
        b.ne    1b
        mov     x13, #1
2:      ldxr    x9, [x11]
        stxr    w12, x13, [x11]
        cbnz    w12, 2b
        cbz     x13, 3f
        mov     x13, #0
        b       2b
3:      mov     w10, #2
        stlr    w10, [x20]

        add     x11, x20, #128
4:      ldar    w10, [x20]
        cmp     w10, #3
        b.ne    4b
        mov     x13, #1
5:      ldxp    x9, x10, [x11]
        stxp    w12, x13, x13, [x11]
        cbnz    w12, 5b
        cbz     x13, 6f
        mov     x13, #0
        b       5b
6:      mov     w10, #4
        stlr    w10, [x20]
        b       end

juggle: adrp    x20, shared
        add     x20, x20, :lo12:shared
        add     x11, x20, #192
        ldr     x15, =ROUNDS
1:      ldaxr   x9, [x11]
        cbz     x9, 2f
        ldr     x10, [x9]
        stlxr   w12, x10, [x11]
        cbnz    w12, 1b
        mov     x19, #101               // nobody else has it
        add     x13, x9, #8
        mov     x14, #1
        swpal   x14, x14, [x13]
        cbnz    x14, fail
        stlr    xzr, [x13]
3:      ldxr    x10, [x11]
        str     x10, [x9]
        stlxr   w12, x9, [x11]
        cbnz    w12, 3b
        b       4f
2:      clrex
4:      subs    x15, x15, #1
        b.ne    1b
        mov     w14, #1
        ldaddal w14, w9, [x20]
        mov     x0, #0x101              // wake all
        mov     x1, x20
        mov     x2, #0
        mov     x16, #516               // ulock_wake
        svc     #0x80
end:    mov     x0, #0
        mov     x1, #0
        mov     x2, #0
        mov     x3, #0
        mov     x16, #361               // bsdthread_terminate
        svc     #0x80
        brk     #0

        .data
        .balign 64
shared: .space  256                     // the step, one register, two registers, the list
nodes:  .space  64 * NODES
registration:
        .quad   56, 0, 0
        .word   TSD, 0, SELF, 0
        .quad   0, 0
