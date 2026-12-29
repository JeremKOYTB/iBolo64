// SPDX-License-Identifier: GPL-3.0-or-later

// fork() while other threads are inside the kernel's and the JIT's locks. The child must
// be able to use memory, atomics and threads of its own.
// Exits with 0, or with the number of the failed check. Children fail with 100+.
        .arch armv8.5-a+lse

        .equ    BUSY, 4
        .equ    ROUNDS, 60

        .text
        .globl  _start
_start:
        adrp    x20, cell
        add     x20, x20, :lo12:cell
        adrp    x0, thread_start
        add     x0, x0, :lo12:thread_start
        mov     x1, #0
        mov     x2, #0x1000
        mov     x3, #0
        mov     x4, #0
        mov     x5, #0
        mov     x16, #366               // bsdthread_register
        svc     #0x80
        mov     x19, #1
        b.cs    fail

        mov     x21, #BUSY
1:      adr     x22, busy
        bl      spawn
        mov     x19, #2
        b.cs    fail
        subs    x21, x21, #1
        b.ne    1b

        mov     x21, #ROUNDS
round:  mov     x16, #2                 // fork
        svc     #0x80
        mov     x19, #3
        b.cs    fail
        cbnz    x1, child
        mov     x22, x0
        sub     sp, sp, #16
        mov     x1, sp
        mov     x2, #0
        mov     x3, #0
        mov     x16, #7                 // wait4
        svc     #0x80
        ldr     w9, [sp]
        add     sp, sp, #16
        mov     x19, #4
        b.cs    fail
        mov     x19, #5
        cmp     x0, x22
        b.ne    fail
        lsr     w19, w9, #8
        cmp     w19, #42
        b.ne    fail
        subs    x21, x21, #1
        b.ne    round
        mov     x19, #0
fail:   mov     x0, x19
        mov     x16, #1
        svc     #0x80
        brk     #0

child:
        mov     x19, #101
        bl      map_page
        b.cs    fail
        str     x19, [x0]
        str     wzr, [x20, #64]
        adr     x22, child_thread
        bl      spawn
        mov     x19, #102
        b.cs    fail
2:      add     x9, x20, #64
        ldar    w2, [x9]
        cbnz    w2, 3f
        mov     x0, #1
        add     x1, x20, #64
        mov     x2, #0
        mov     x3, #0
        mov     x16, #515               // ulock_wait
        svc     #0x80
        mov     x19, #103
        b.cs    fail
        b       2b
3:      mov     x19, #42
        b       fail

// Returns a fresh page in x0; carry set on failure.
map_page:
        mov     x0, #0
        mov     x1, #0x4000
        mov     x2, #3
        mov     x3, #0x1002
        mov     x4, #-1
        mov     x5, #0
        mov     x16, #197               // mmap
        svc     #0x80
        ret

// Starts a thread at x22; carry set on failure.
spawn:  mov     x24, x30
        bl      map_page
        b.cs    4f
        add     x2, x0, #0x2000         // stack below, pthread above
        mov     x3, x2
        mov     x0, x22
        mov     x1, #0
        movz    w4, #0x0100, lsl #16
        mov     x16, #360               // bsdthread_create
        svc     #0x80
4:      ret     x24

thread_start:
        br      x2

busy:   adrp    x20, cell
        add     x20, x20, :lo12:cell
5:      bl      map_page
        mov     x19, #6
        b.cs    fail
        str     x19, [x0]
        mov     x1, #0x4000
        mov     x16, #73                // munmap
        svc     #0x80
        mov     x9, #500
6:      ldxr    x10, [x20]
        add     x10, x10, #1
        stxr    w11, x10, [x20]
        subs    x9, x9, #1
        b.ne    6b
        b       5b

child_thread:
        adrp    x20, cell + 64
        add     x20, x20, :lo12:cell + 64
        mov     w9, #1
        ldaddal w9, w10, [x20]
        mov     x0, #1
        mov     x1, x20
        mov     x2, #0
        mov     x16, #516               // ulock_wake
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
cell:   .space  128
