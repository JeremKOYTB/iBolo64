// SPDX-License-Identifier: GPL-3.0-or-later

// Threads run together, count with both kinds of atomics, and end with a ulock wake.
// Exits with 0, or with the number of the failed check. Threads fail with 100+.
        .arch armv8.5-a+lse

        .equ    THREADS, 8
        .equ    ROUNDS, 20000
        .equ    TSD, 0xe0
        .equ    SELF, 24                // the thread port's slot in the TSD

        .text
        .globl  _start
_start:
        adrp    x20, counters
        add     x20, x20, :lo12:counters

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

        // Nobody waits: ENOENT
        mov     x0, #1
        mov     x1, x20
        mov     x2, #0
        mov     x16, #516               // ulock_wake
        svc     #0x80
        mov     x19, #2
        b.cc    fail
        cmp     x0, #2
        b.ne    fail

        // 20 ms pass: ETIMEDOUT
        mov     x0, #1
        mov     x1, x20
        mov     x2, #0
        mov     x3, #20000
        mov     x16, #515               // ulock_wait
        svc     #0x80
        mov     x19, #3
        b.cc    fail
        cmp     x0, #60
        b.ne    fail

        // The value differs: returns at once
        mov     x0, #1
        mov     x1, x20
        mov     x2, #7
        mov     x3, #0
        mov     x16, #515
        svc     #0x80
        mov     x19, #4
        b.cs    fail

        mov     x21, #0
create: mov     x0, #0
        mov     x1, #0x8000
        mov     x2, #3
        mov     x3, #0x1002
        mov     x4, #-1
        mov     x5, #0
        mov     x16, #197               // mmap: stack below, pthread above
        svc     #0x80
        mov     x19, #5
        b.cs    fail
        add     x3, x0, #0x4000
        mov     x2, x3
        adr     x0, thread_body
        add     x1, x21, #1000
        movz    w4, #0x0100, lsl #16    // PTHREAD_START_CUSTOM
        mov     x16, #360               // bsdthread_create
        svc     #0x80
        mov     x19, #6
        b.cs    fail
        add     x21, x21, #1
        cmp     x21, #THREADS
        b.ne    create

wait:   ldar    w2, [x20]               // how many are done
        cmp     w2, #THREADS
        b.eq    done
        mov     x0, #1
        mov     x1, x20
        mov     x3, #0
        mov     x16, #515
        svc     #0x80
        mov     x19, #7
        b.cs    fail
        b       wait
done:
        ldr     x9, =THREADS * ROUNDS
        mov     x19, #8
        ldr     x0, [x20, #64]
        cmp     x0, x9
        b.ne    fail
        mov     x19, #9
        ldr     x0, [x20, #128]
        cmp     x0, x9
        b.ne    fail
        mov     x19, #10
        ldr     x0, [x20, #192]         // sum of the arguments
        ldr     x9, =THREADS * 1000 + THREADS * (THREADS - 1) / 2
        cmp     x0, x9
        b.ne    fail
        mov     x19, #0
fail:   mov     x0, x19
        mov     x16, #1
        svc     #0x80
        brk     #0

// x0 pthread, x1 port, x2 function, x3 argument, x4 stack, x5 flags
thread_start:
        mov     x19, #101
        mrs     x9, tpidrro_el0
        add     x10, x0, #TSD
        cmp     x9, x10
        b.ne    fail
        mov     x19, #102
        ldr     w10, [x9, #SELF]
        cbz     w10, fail
        cmp     w10, w1
        b.ne    fail
        mov     x19, #103
        cmp     sp, x4
        b.ne    fail
        br      x2

thread_body:
        adrp    x20, counters
        add     x20, x20, :lo12:counters
        add     x11, x20, #64
        add     x12, x20, #128
        add     x13, x20, #192
        ldadd   x3, xzr, [x13]
        mov     x14, #1
        ldr     x15, =ROUNDS
1:      ldxr    x9, [x11]
        add     x9, x9, #1
        stxr    w10, x9, [x11]
        cbnz    w10, 1b
        ldadd   x14, xzr, [x12]
        subs    x15, x15, #1
        b.ne    1b
        ldaddal w14, w9, [x20]
        mov     x0, #0x101              // wake all
        mov     x1, x20
        mov     x2, #0
        mov     x16, #516
        svc     #0x80
        mov     x0, #0
        mov     x1, #0
        mov     x2, #0
        mov     x3, #0
        mov     x16, #361               // bsdthread_terminate
        svc     #0x80
        brk     #0

        .data
        .balign 64
counters:
        .space  256
registration:
        .quad   56, 0, 0
        .word   TSD, 0, SELF, 0
        .quad   0, 0
