// SPDX-License-Identifier: GPL-3.0-or-later

// A kqueue that another kqueue watches: it is readable while it has something to deliver.
// And one that stays while semaphores are closed.
// Exits with 0, or with the number of the failed check.
        .arch armv8.5-a+lse

        .macro  check number            // names the check that the next branches to fail belong to
        mov     x19, \number
        .endm
        // kevent(queue, change, change ? 1 : 0, event, 1, time)
        .macro  kevent queue, change, changes, events, time
        mov     x0, \queue
        adrp    x1, \change
        add     x1, x1, :lo12:\change
        mov     x2, \changes
        adrp    x3, event
        add     x3, x3, :lo12:event
        mov     x4, \events
        adrp    x5, \time
        add     x5, x5, :lo12:\time
        mov     x16, #363
        svc     #0x80
        b.cs    fail
        .endm
        .macro  expect value
        cmp     x0, \value
        b.ne    fail
        .endm
        .macro  expect_inner            // the event is that the inner queue is readable
        adrp    x1, event
        add     x1, x1, :lo12:event
        ldr     x2, [x1]
        cmp     x2, x20
        b.ne    fail
        ldrsh   w2, [x1, #8]
        cmn     w2, #1
        b.ne    fail
        .endm

        .text
        .globl  _start
_start: check   #1
        mov     x16, #362               // kqueue
        svc     #0x80
        b.cs    fail
        mov     x20, x0                 // the inner one
        mov     x16, #362
        svc     #0x80
        b.cs    fail
        mov     x21, x0                 // the outer one
        adrp    x1, watch
        add     x1, x1, :lo12:watch
        str     x20, [x1]

        check   #2                      // watched while it is empty
        kevent  x21, watch, #1, #0, now
        expect  #0
        kevent  x21, watch, #0, #1, now
        expect  #0

        check   #3                      // an event of the inner queue wakes the outer one
        kevent  x20, user, #1, #0, now
        kevent  x20, trigger, #1, #0, now
        kevent  x21, watch, #0, #1, long
        expect  #1
        expect_inner

        check   #4                      // the inner queue still has it
        kevent  x20, watch, #0, #1, now
        expect  #1

        check   #5                      // delivered: the outer one is quiet again
        kevent  x21, watch, #0, #1, now
        expect  #0

        check   #6                      // watched when it already has something
        mov     x16, #362
        svc     #0x80
        b.cs    fail
        mov     x21, x0
        kevent  x20, trigger, #1, #0, now
        kevent  x21, watch, #1, #1, long
        expect  #1
        expect_inner
        check   #7                      // closing a semaphore leaves the queues alone
        mov     x22, #4
1:      adrp    x0, name
        add     x0, x0, :lo12:name
        add     w1, w22, #'a'
        strb    w1, [x0]
        mov     x1, #0x200              // O_CREAT
        mov     x2, #0600
        mov     x3, #0
        mov     x16, #268               // sem_open
        svc     #0x80
        b.cs    fail
        str     x0, [sp, #-16]!
        subs    x22, x22, #1
        b.ne    1b
        mov     x22, #4
2:      ldr     x0, [sp], #16
        mov     x16, #269               // sem_close
        svc     #0x80
        b.cs    fail
        subs    x22, x22, #1
        b.ne    2b
        kevent  x20, trigger, #1, #0, now
        kevent  x20, watch, #0, #1, now
        expect  #1
        check   #0

fail:   mov     x0, x19
        mov     x16, #1
        svc     #0x80

        .data
        .balign 8
watch:  .quad   0                       // EVFILT_READ, EV_ADD
        .hword  0xffff, 0x1
        .word   0
        .quad   0, 0
user:   .quad   7                       // EVFILT_USER, EV_ADD | EV_CLEAR
        .hword  0xfff6, 0x21
        .word   0
        .quad   0, 0
trigger:.quad   7                       // NOTE_TRIGGER
        .hword  0xfff6, 0
        .word   0x01000000
        .quad   0, 0
now:    .quad   0, 0
long:   .quad   5, 0
name:   .asciz  "x-queues-test"
        .bss
        .balign 8
event:  .zero   32
