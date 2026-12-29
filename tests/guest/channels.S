// SPDX-License-Identifier: GPL-3.0-or-later

// Pipes and local sockets between processes: waiting, ends of dead processes, files in
// messages, names in the file system, poll().
// Exits with 0, or with the number of the failed check. Children fail with 100+.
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
        .macro  expect_error value
        b.cc    fail
        cmp     x0, \value
        b.ne    fail
        .endm
        .macro  expect value
        b.cs    fail
        cmp     x0, \value
        b.ne    fail
        .endm
        .macro  close fd
        mov     x0, \fd
        call    #6
        b.cs    fail
        .endm
        .macro  reap                    // the child in x21 must have ended with 0
        mov     x0, x21
        addr    x1, word
        mov     x2, #0
        mov     x3, #0
        call    #7
        b.cs    fail
        addr    x1, word
        ldr     w0, [x1]
        cbnz    w0, fail
        .endm

        .text
        .globl  _start
_start: check   #1                      // a pipe from a child, larger than its room
        call    #42
        b.cs    fail
        mov     x20, x0                 // read end
        mov     x22, x1                 // write end
        call    #2
        b.cs    fail
        cbnz    x1, writer
        mov     x21, x0
        close   x22
        mov     x24, #0
1:      mov     x0, x20
        addr    x1, buffer
        mov     x2, #0x10000
        call    #3
        b.cs    fail
        add     x24, x24, x0
        cbnz    x0, 1b                  // until the writer has gone
        check   #2
        mov     x0, #0x30000
        cmp     x24, x0
        b.ne    fail
        reap
        close   x20

        check   #3                      // socketpair(AF_UNIX, SOCK_STREAM)
        mov     x0, #1
        mov     x1, #1
        mov     x2, #0
        addr    x3, pair
        call    #135
        b.cs    fail
        addr    x3, pair
        ldp     w25, w26, [x3]

        check   #4                      // nothing to read: poll() times out, MSG_DONTWAIT is EAGAIN
        addr    x0, polled
        str     w25, [x0]
        mov     x1, #1
        mov     x2, #20
        call    #230
        expect  #0
        mov     x0, x25
        addr    x1, buffer
        mov     x2, #16
        mov     x3, #0x80
        mov     x4, #0
        mov     x5, #0
        call    #29
        expect_error #35

        check   #5                      // the child sends the write end of a pipe across
        call    #42
        b.cs    fail
        mov     x20, x0
        mov     x22, x1
        call    #2
        b.cs    fail
        cbnz    x1, passer
        mov     x21, x0
        close   x22
        check   #6
        addr    x0, polled
        mov     x1, #1
        mov     x2, #-1
        call    #230
        expect  #1
        addr    x0, polled
        ldrh    w0, [x0, #6]
        cmp     w0, #1                  // POLLIN
        b.ne    fail
        check   #7                      // recvmsg
        mov     x0, x25
        addr    x1, message
        mov     x2, #0
        call    #27
        expect  #1
        addr    x1, control
        ldr     w0, [x1]
        cmp     w0, #16
        b.ne    fail
        ldr     w22, [x1, #12]
        reap
        check   #8                      // it is the only write end now
        mov     x0, x22
        addr    x1, buffer
        mov     x2, #5
        call    #4
        expect  #5
        mov     x0, x20
        addr    x1, buffer
        mov     x2, #64
        call    #3
        expect  #5
        close   x22
        mov     x0, x20
        addr    x1, buffer
        mov     x2, #64
        call    #3
        expect  #0
        close   x20

        check   #9                      // the other end closed: end of file
        close   x26
        mov     x0, x25
        addr    x1, buffer
        mov     x2, #64
        call    #3
        expect  #0
        close   x25

        check   #10                     // a named socket; again: EADDRINUSE
        addr    x0, name + 2
        call    #10
        mov     x0, #1
        mov     x1, #1
        mov     x2, #0
        call    #97
        b.cs    fail
        mov     x20, x0
        addr    x1, name
        mov     x2, #106
        call    #104
        b.cs    fail
        mov     x0, #1
        mov     x1, #1
        mov     x2, #0
        call    #97
        b.cs    fail
        mov     x22, x0
        addr    x1, name
        mov     x2, #106
        call    #104
        expect_error #48
        check   #11                     // nobody listens yet: ECONNREFUSED
        mov     x0, x22
        addr    x1, name
        mov     x2, #106
        call    #98
        expect_error #61
        close   x22
        check   #12
        mov     x0, x20
        mov     x1, #5
        call    #106
        b.cs    fail
        call    #2
        b.cs    fail
        cbnz    x1, client
        mov     x21, x0
        check   #13                     // accept, and who is there: LOCAL_PEERPID
        mov     x0, x20
        mov     x1, #0
        mov     x2, #0
        call    #30
        b.cs    fail
        mov     x25, x0
        mov     x1, #0
        mov     x2, #2
        addr    x3, word
        addr    x4, size
        call    #118
        b.cs    fail
        addr    x3, word
        ldr     w0, [x3]
        cmp     w0, w21
        b.ne    fail
        check   #14
        mov     x0, x25
        addr    x1, buffer
        mov     x2, #64
        call    #3
        expect  #3
        mov     x0, x25
        addr    x1, buffer
        mov     x2, #3
        call    #4
        expect  #3
        reap
        close   x25
        close   x20
        check   #0
fail:   mov     x0, x19
        call    #1
        brk     #0

writer: check   #101
        close   x20
        mov     x0, x22
        addr    x1, buffer
        mov     x2, #0x30000
        call    #4
        b.cs    fail
        cmp     x0, #0x30, lsl #12
        b.ne    fail
        check   #0
        b       fail

passer: check   #102
        addr    x1, control
        str     w22, [x1, #12]
        addr    x1, message             // sendmsg
        mov     x0, x26
        mov     x2, #0
        call    #28
        expect  #1
        check   #0
        b       fail

client: check   #103
        mov     x0, #1
        mov     x1, #1
        mov     x2, #0
        call    #97
        b.cs    fail
        mov     x22, x0
        addr    x1, name
        mov     x2, #106
        call    #98
        b.cs    fail
        check   #104
        mov     x0, x22
        addr    x1, buffer
        mov     x2, #3
        call    #4
        expect  #3
        mov     x0, x22
        addr    x1, buffer
        mov     x2, #64
        call    #3
        expect  #3
        check   #0
        b       fail

        .data
        .balign 16
message:.quad   0                       // name
        .quad   0
        .quad   piece
        .quad   1
        .quad   control
        .word   16
        .word   0
piece:  .quad   buffer
        .quad   1
control:.word   16                      // one descriptor: SOL_SOCKET, SCM_RIGHTS
        .word   0xffff
        .word   1
        .word   0
pair:   .quad   0
word:   .word   0
size:   .word   4
polled: .word   0                       // POLLIN
        .hword  1
        .hword  0
name:   .byte   106, 1
        .asciz  "/socket"
        .zero   104
        .bss
        .balign 16
buffer: .zero   0x30000