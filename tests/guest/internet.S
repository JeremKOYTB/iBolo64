// SPDX-License-Identifier: GPL-3.0-or-later

// Internet sockets within the machine: names, connections, the end of a stream, datagrams and
// what is told of them, refusals. Nothing here leaves the PC.
// Exits with 0, or with the number of the failed check.
        .arch armv8.5-a+lse

        .macro  call number
        mov     x16, \number
        svc     #0x80
        .endm
        .macro  check number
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
        .macro  socket type             // AF_INET
        mov     x0, #2
        mov     x1, \type
        mov     x2, #0
        call    #97
        b.cs    fail
        .endm
        .macro  bind_any fd             // to a free port of the loopback, which `target` then names
        mov     x0, \fd
        addr    x1, anywhere
        mov     x2, #16
        call    #104
        expect  #0
        mov     x0, \fd
        addr    x1, target
        addr    x2, size
        mov     w3, #16
        str     w3, [x2]
        call    #32
        expect  #0
        .endm
        .macro  connect fd
        mov     x0, \fd
        addr    x1, target
        mov     x2, #16
        call    #98
        .endm

        .text
        .globl  _start
_start: check   #1                      // a listening socket has a port of its own
        socket  #1
        mov     x20, x0
        bind_any x20
        addr    x1, target
        ldrh    w2, [x1, #2]
        cbz     w2, fail
        check   #2                      // which nobody else can take
        socket  #1
        mov     x21, x0
        mov     x0, x21
        addr    x1, target
        mov     x2, #16
        call    #104
        expect_error #48
        check   #3                      // nobody listens yet
        connect x21
        expect_error #61
        mov     x0, x21
        call    #6
        check   #4
        mov     x0, x20
        mov     x1, #4
        call    #106
        expect  #0
        socket  #1
        mov     x21, x0
        connect x21
        expect  #0
        check   #5                      // the accepted end knows the client by its name
        mov     x0, x20
        addr    x1, peer
        addr    x2, size
        mov     w3, #16
        str     w3, [x2]
        call    #30
        b.cs    fail
        mov     x22, x0
        mov     x0, x21
        addr    x1, buffer
        addr    x2, size
        call    #32
        expect  #0
        addr    x1, buffer
        addr    x2, peer
        ldr     x3, [x1]
        ldr     x4, [x2]
        cmp     x3, x4
        b.ne    fail
        check   #6                      // data, then the end of the stream; the way back stays open
        mov     x0, x21
        addr    x1, text
        mov     x2, #5
        call    #4
        expect  #5
        mov     x0, x21
        mov     x1, #1
        call    #134
        expect  #0
        mov     x0, x22
        addr    x1, buffer
        mov     x2, #64
        call    #3
        expect  #5
        mov     x0, x22
        addr    x1, buffer
        mov     x2, #64
        call    #3
        expect  #0
        check   #7
        mov     x0, x22
        addr    x1, text
        mov     x2, #3
        call    #4
        expect  #3
        mov     x0, x21
        addr    x1, buffer
        mov     x2, #64
        call    #3
        expect  #3

        check   #8                      // datagrams, with the interface and address they came to
        socket  #2
        mov     x23, x0
        bind_any x23
        mov     x0, x23
        mov     x1, #0
        mov     x2, #26
        addr    x3, one
        mov     x4, #4
        call    #105
        expect  #0
        socket  #2
        mov     x24, x0
        mov     x0, x24
        addr    x1, text
        mov     x2, #5
        mov     x3, #0
        addr    x4, target
        mov     x5, #16
        call    #133
        expect  #5
        check   #9
        mov     x0, x23
        addr    x1, message
        mov     x2, #0
        call    #27
        expect  #5
        addr    x1, message
        ldr     w2, [x1, #40]           // size of the control data
        cmp     w2, #24
        b.ne    fail
        addr    x1, control
        ldr     w2, [x1, #12]           // lo0
        cmp     w2, #1
        b.ne    fail
        ldr     w2, [x1, #20]           // 127.0.0.1
        mov     w3, #0x007f
        movk    w3, #0x0100, lsl #16
        cmp     w2, w3
        b.ne    fail
        check   #10                     // an answer to the name that came along
        mov     x0, x23
        addr    x1, text
        mov     x2, #2
        mov     x3, #0
        addr    x4, peer
        mov     x5, #16
        call    #133
        expect  #2
        mov     x0, x24
        addr    x1, buffer
        mov     x2, #64
        call    #3
        expect  #2

        check   #11                     // a network path: a client, whose result makes it readable
        mov     x0, #0
        call    #501
        b.cs    fail
        mov     x25, x0
        mov     x1, #1
        addr    x2, client
        mov     x3, #16
        addr    x4, text
        mov     x5, #5
        call    #502
        expect  #0
        addr    x0, polled
        str     w25, [x0]
        mov     x1, #1
        mov     x2, #0
        call    #230
        expect  #1
        check   #12
        mov     x0, x25
        mov     x1, #4
        addr    x2, client
        mov     x3, #16
        addr    x4, buffer
        mov     x5, #1024
        call    #502
        b.cs    fail
        cbz     x0, fail
        addr    x0, polled
        mov     x1, #1
        mov     x2, #0
        call    #230
        expect  #0
        mov     x19, #0
fail:   mov     x0, x19
        call    #1

        .data
        .balign 16
message:.quad   peer
        .word   16
        .word   0
        .quad   piece
        .quad   1
        .quad   control
        .word   64
        .word   0
piece:  .quad   buffer
        .quad   64
anywhere:
        .byte   16, 2, 0, 0, 127, 0, 0, 1
        .quad   0
text:   .ascii  "hello"
        .balign 4
one:    .word   1
size:   .word   16
polled: .word   0
        .hword  1
        .hword  0
        .bss
        .balign 16
target: .zero   16
peer:   .zero   16
client: .zero   16
control:.zero   64
buffer: .zero   1024
