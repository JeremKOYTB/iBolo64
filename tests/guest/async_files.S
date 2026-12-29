// SPDX-License-Identifier: GPL-3.0-or-later

// Asynchronous files: a write, its outcome, a read, a list, and what is refused.
// Exits with 0, or with the number of the failed check. The child fails with 100+.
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
        .macro  expect value
        b.cs    fail
        cmp     x0, \value
        b.ne    fail
        .endm
        .macro  expect_error value
        b.cc    fail
        cmp     x0, \value
        b.ne    fail
        .endm

        .text
        .globl  _start
_start: check   #1                      // O_RDWR | O_CREAT | O_TRUNC
        addr    x0, name
        mov     x1, #0x602
        mov     x2, #0644
        call    #5
        b.cs    fail
        mov     x20, x0
        addr    x21, writing
        addr    x22, reading
        str     w20, [x21]
        str     w20, [x22]
        addr    x9, text
        str     x9, [x21, #16]
        addr    x9, buffer
        str     x9, [x22, #16]
        addr    x23, list
        stp     x21, x22, [x23]

        check   #2                      // nothing is known of it yet
        mov     x0, x21
        call    #317
        expect_error #22

        check   #3                      // aio_write
        mov     x0, x21
        call    #319
        expect  #0
        check   #4                      // aio_suspend
        mov     x0, x23
        mov     x1, #1
        mov     x2, #0
        call    #315
        expect  #0
        check   #5                      // aio_error
        mov     x0, x21
        call    #317
        expect  #0
        check   #6                      // the same request again: EAGAIN
        mov     x0, x21
        call    #319
        expect_error #35

        check   #7                      // a child has none of them
        call    #2
        b.cs    fail
        cbnz    x1, child
        addr    x1, status
        mov     x2, #0
        mov     x3, #0
        call    #7
        b.cs    fail
        addr    x9, status
        ldr     w9, [x9]
        cbnz    w9, fail

        check   #8                      // aio_return, once
        mov     x0, x21
        call    #314
        expect  #12
        mov     x0, x21
        call    #314
        expect_error #22

        check   #9                      // aio_fsync(O_SYNC)
        mov     x0, #0x80
        mov     x1, x21
        call    #313
        expect  #0
        mov     x0, x21
        call    #314
        expect  #0

        check   #10                     // aio_read from the same offset
        mov     x0, x22
        call    #318
        expect  #0
        mov     x0, x22
        call    #314
        expect  #12
        bl      compare

        check   #11                     // aio_cancel: all done
        mov     x0, x20
        mov     x1, #0
        call    #316
        expect  #1

        check   #12                     // lio_listio(LIO_WAIT): writes, then reads
        addr    x9, buffer
        stp     xzr, xzr, [x9]
        mov     x0, #2
        mov     x1, x23
        mov     x2, #2
        mov     x3, #0
        call    #320
        expect  #0
        mov     x0, x21
        call    #314
        expect  #12
        mov     x0, x22
        call    #314
        expect  #12
        bl      compare

        check   #13                     // memory that is not there: the request fails, not the call
        str     xzr, [x23]
        mov     x9, #0x1000
        str     x9, [x22, #16]
        mov     x0, x22
        call    #318
        expect  #0
        mov     x0, x22
        call    #317
        expect  #14
        mov     x0, x22
        call    #314
        b.cs    fail
        cmn     x0, #1
        b.ne    fail

        check   #14                     // a descriptor that is not open: EBADF, and nothing is kept
        mov     w9, #200
        str     w9, [x21]
        mov     x0, x21
        call    #319
        expect_error #9
        mov     x0, x21
        call    #317
        expect_error #22

        mov     x19, #0
fail:   mov     x0, x19
        call    #1
        brk     #0

compare:
        addr    x9, text
        addr    x10, buffer
        ldr     x11, [x9]
        ldr     x12, [x10]
        cmp     x11, x12
        b.ne    fail
        ldr     w11, [x9, #8]
        ldr     w12, [x10, #8]
        cmp     w11, w12
        b.ne    fail
        ret

child:  check   #101
        mov     x0, x21
        call    #317
        expect_error #22
        mov     x19, #0
        b       fail

        .data
name:   .asciz  "/async"
        .balign 8
text:   .ascii  "hello files\n"
        .balign 8
        .macro  request operation       // struct aiocb at offset 5
        .word   0, 0
        .quad   5, 0, 12
        .word   0, 0
        .word   0, 0
        .quad   0, 0, 0
        .word   \operation, 0
        .endm
writing: request 2
reading: request 1
list:   .quad   0, 0
buffer: .quad   0, 0
status: .word   0
