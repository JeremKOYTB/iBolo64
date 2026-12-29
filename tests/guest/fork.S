// SPDX-License-Identifier: GPL-3.0-or-later

// fork() keeps addresses and separates memory; wait4() reports the child's exit code.
// Exits with 0, or with the number of the failed check. Child failures exit with 100+.
        .arch armv8.5-a+lse

        .text
        .globl  _start
_start:
        adrp    x20, cell
        add     x20, x20, :lo12:cell
        mov     x23, #50                // rounds, to catch unreliable cloning

round:
        mov     x0, #1
        str     x0, [x20]
        mov     x16, #2                 // fork
        svc     #0x80
        mov     x19, #1
        b.cs    fail
        cbnz    x1, child               // x1 is 1 in the child
        mov     x21, x0
        cbz     x21, fail

        sub     sp, sp, #16
        str     xzr, [sp]
        mov     x0, x21
        mov     x1, sp
        mov     x2, #0
        mov     x3, #0
        mov     x16, #7                 // wait4
        svc     #0x80
        ldr     w22, [sp]
        add     sp, sp, #16
        mov     x19, #2
        b.cs    fail
        mov     x19, #3
        cmp     x0, x21
        b.ne    fail
        mov     x19, #4
        mov     w9, #(42 << 8)
        cmp     w22, w9
        b.ne    fail
        // The child's store must not show here.
        mov     x19, #5
        ldr     x0, [x20]
        cmp     x0, #1
        b.ne    fail
        subs    x23, x23, #1
        b.ne    round

        // No child is left: ECHILD
        mov     x0, #-1
        mov     x1, #0
        mov     x2, #0
        mov     x3, #0
        mov     x16, #7
        svc     #0x80
        mov     x19, #6
        b.cc    fail
        cmp     x0, #10
        b.ne    fail
        mov     x19, #0
fail:
        mov     x0, x19
        mov     x16, #1
        svc     #0x80
        brk     #0

child:
        // Code the parent never ran, so the child's own JIT has to translate it.
        mov     x19, #101
        ldr     x0, [x20]
        cmp     x0, #1
        b.ne    fail
        mov     x0, #4
        ldaddal x0, x1, [x20]
        ldr     x0, [x20]
        mov     x19, #102
        cmp     x0, #5
        b.ne    fail
        mov     x0, #0
        mov     x1, #0x4000
        mov     x2, #3
        mov     x3, #0x1002
        mov     x4, #-1
        mov     x5, #0
        mov     x16, #197               // mmap
        svc     #0x80
        mov     x19, #103
        b.cs    fail
        str     x19, [x0]
        mov     x19, #42
        b       fail

        .data
        .balign 16
cell:   .quad   0
