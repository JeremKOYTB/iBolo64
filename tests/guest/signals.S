// SPDX-License-Identifier: GPL-3.0-or-later

// Signals: handlers and what they get, masks, sigsuspend, timers, faults, restarted calls and
// the ends of processes. Exits with 0, or with the number of the failed check.
        .arch armv8.5-a

        .equ    SIGKILL, 9
        .equ    SIGSEGV, 11
        .equ    SIGALRM, 14
        .equ    SIGTERM, 15
        .equ    SIGCHLD, 20
        .equ    SIGUSR1, 30
        .equ    SA_RESTART, 2
        .equ    SA_SIGINFO, 0x40

        .macro  call number
        mov     x16, #\number
        svc     #0x80
        .endm
        .macro  check number
        mov     x19, #\number
        .endm
        // Installs `handler` with `flags`; an empty mask.
        .macro  handle signal, handler, flags
        adrp    x1, action
        add     x1, x1, :lo12:action
        adr     x0, \handler
        adr     x2, trampoline
        stp     x0, x2, [x1]
        mov     w0, #0
        mov     w2, #\flags
        stp     w0, w2, [x1, #16]
        mov     x0, #\signal
        mov     x2, #0
        call    46                      // sigaction
        b.cs    fail
        .endm
        .macro  mask how, bits
        adrp    x1, set
        add     x1, x1, :lo12:set
        ldr     w0, =\bits
        str     w0, [x1]
        mov     x0, #\how
        mov     x2, #0
        call    48                      // sigprocmask
        b.cs    fail
        .endm

        // proc_info() of a process
        .macro  control number, pid, flavor, argument
        mov     x1, \pid
        mov     x0, #\number
        mov     x2, #\flavor
        mov     x3, #\argument
        mov     x4, #0
        mov     x5, #0
        call    336
        .endm

        .text
        .globl  _start
_start:
        adrp    x20, seen
        add     x20, x20, :lo12:seen
        call    20                      // getpid
        mov     x21, x0

        // A handler runs before kill() returns, and every register comes back
        check   1
        handle  SIGUSR1, count, SA_SIGINFO
        fmov    d8, #3.0
        mov     x22, #1234
        mov     x0, x21
        mov     x1, #SIGUSR1
        call    37                      // kill
        b.cs    fail
        cmp     x22, #1234
        b.ne    fail
        fmov    d9, #3.0
        fcmp    d8, d9
        b.ne    fail
        check   2
        ldr     w0, [x20]
        cmp     w0, #1
        b.ne    fail
        ldr     w0, [x20, #4]           // signo
        cmp     w0, #SIGUSR1
        b.ne    fail
        ldr     w0, [x20, #8]           // the sender
        cmp     w0, w21
        b.ne    fail

        // Blocked: stays pending
        check   3
        mask    1, (1 << (SIGUSR1 - 1))
        mov     x0, x21
        mov     x1, #SIGUSR1
        call    37
        b.cs    fail
        ldr     w0, [x20]
        cmp     w0, #1
        b.ne    fail
        check   4
        adrp    x0, set
        add     x0, x0, :lo12:set
        call    52                      // sigpending
        adrp    x0, set
        ldr     w0, [x0, :lo12:set]
        mov     w1, #(1 << (SIGUSR1 - 1))
        cmp     w0, w1
        b.ne    fail

        // sigsuspend() lets it in and puts the mask back
        check   5
        mov     x0, #0
        call    111                     // sigsuspend
        b.cc    fail
        cmp     x0, #4                  // EINTR
        b.ne    fail
        ldr     w0, [x20]
        cmp     w0, #2
        b.ne    fail
        check   6
        mov     x0, #1
        mov     x1, #0
        adrp    x2, set
        add     x2, x2, :lo12:set
        call    48
        adrp    x0, set
        ldr     w0, [x0, :lo12:set]
        mov     w1, #(1 << (SIGUSR1 - 1))
        cmp     w0, w1
        b.ne    fail

        // A timer ends a wait on an address
        check   7
        handle  SIGALRM, count, 0
        mov     x0, #0
        adrp    x1, timer
        add     x1, x1, :lo12:timer
        mov     x2, #0
        call    83                      // setitimer, 20 ms
        b.cs    fail
        mov     x0, #1
        adrp    x1, set
        add     x1, x1, :lo12:set
        ldr     w2, [x1]
        mov     x3, #0
        call    515                     // ulock_wait
        b.cc    fail
        cmp     x0, #4
        b.ne    fail
        ldr     w0, [x20]
        cmp     w0, #3
        b.ne    fail

        // A handler moves the program past a bad access
        check   8
        handle  SIGSEGV, skip, SA_SIGINFO
        mov     x0, #0x40
        mov     x1, #7
        ldr     x1, [x0]
        cmp     x1, #7
        b.ne    fail
        ldr     x0, [x20, #16]          // the address
        cmp     x0, #0x40
        b.ne    fail
        str     xzr, [x20, #16]
        mov     x0, #0x48
        ldadd   x1, x1, [x0]            // likewise for an atomic one
        cmp     x1, #7
        b.ne    fail
        ldr     x0, [x20, #16]
        cmp     x0, #0x48
        b.ne    fail
        str     xzr, [x20, #16]
        ldr     x9, [x20, #16]          // likewise at an offset from a base with a tag
        add     x9, x9, #0x100
        orr     x9, x9, #0x0700000000000000
        mov     x1, #7
        ldr     x1, [x9, #-0x40]
        cmp     x1, #7
        b.ne    fail
        ldr     x0, [x20, #16]
        and     x0, x0, #0x00ffffffffffffff
        cmp     x0, #0xc0
        b.ne    fail
        str     x1, [x9, #8]
        ldr     x0, [x20, #16]
        and     x0, x0, #0x00ffffffffffffff
        cmp     x0, #0x108
        b.ne    fail
        str     xzr, [x20, #16]

        // A child ends by the default action; wait4() goes on after the SIGCHLD of another
        check   9
        handle  SIGCHLD, count, SA_RESTART
        str     wzr, [x20]
        call    2                       // fork
        cbnz    x1, sleeper
        mov     x23, x0
        call    2
        cbnz    x1, quitter
        mov     x24, x0
        mov     x0, x23
        adrp    x1, status
        add     x1, x1, :lo12:status
        mov     x2, #0
        mov     x3, #0
        call    7                       // wait4: the sleeper, which the quitter ends
        b.cs    fail
        cmp     x0, x23
        b.ne    fail
        check   10
        adrp    x1, status
        ldr     w0, [x1, :lo12:status]
        cmp     w0, #SIGTERM
        b.ne    fail
        check   11
        mov     x0, x24
        adrp    x1, status
        add     x1, x1, :lo12:status
        mov     x2, #0
        mov     x3, #0
        call    7
        b.cs    fail
        adrp    x1, status
        ldr     w0, [x1, :lo12:status]
        cmp     w0, #(5 << 8)
        b.ne    fail
        ldr     w0, [x20]
        cbz     w0, fail

        // SIGKILL reaches a child that runs guest code without a pause
        check   12
        call    2
        cbnz    x1, spinner
        mov     x23, x0
        mov     x1, #SIGKILL
        call    37
        b.cs    fail
        mov     x0, x23
        adrp    x1, status
        add     x1, x1, :lo12:status
        mov     x2, #0
        mov     x3, #0
        call    7
        b.cs    fail
        adrp    x1, status
        ldr     w0, [x1, :lo12:status]
        cmp     w0, #SIGKILL
        b.ne    fail

        // Nobody there
        check   13
        mov     x0, x23
        mov     x1, #0
        call    37
        b.cc    fail
        cmp     x0, #3                  // ESRCH
        b.ne    fail

        // proc_terminate(): SIGTERM for a process that nobody tracks
        check   14
        control 7, x23, 0, 0
        b.cc    fail
        cmp     x0, #3
        b.ne    fail
        control 7, x21, 0, 0
        b.cc    fail
        cmp     x0, #1                  // EPERM: not itself
        b.ne    fail
        check   15
        call    2
        cbnz    x1, sleeper
        mov     x23, x0
        mov     w24, #SIGTERM
        bl      terminate

        // SIGKILL for one that is tracked and has no work
        check   16
        call    2
        cbnz    x1, tracked
        mov     x23, x0
wait:   control 8, x23, 3, 0            // PROC_DIRTYCONTROL_GET
        b.cs    fail
        cbz     x0, wait
        mov     w24, #SIGKILL
        bl      terminate

        mov     x19, #0
fail:   mov     x0, x19
        call    1
        brk     #1

// Ends the child x23, which has to be by the signal w24.
terminate:
        control 7, x23, 0, 0
        b.cs    fail
        cmp     w0, w24
        b.ne    fail
        mov     x0, x23
        adrp    x1, status
        add     x1, x1, :lo12:status
        mov     x2, #0
        mov     x3, #0
        call    7
        b.cs    fail
        adrp    x1, status
        ldr     w0, [x1, :lo12:status]
        cmp     w0, w24
        b.ne    fail
        ret

tracked:
        call    20
        control 8, x0, 1, 1             // PROC_DIRTYCONTROL_TRACK
sleeper:
        mov     x0, #0
        call    111
        b       sleeper
spinner:
        b       spinner
quitter:
        mov     x0, x23
        mov     x1, #SIGTERM
        call    37
        mov     x0, #5
        call    1

// (handler, style, signal, info, context), as libsystem's _sigtramp
trampoline:
        mov     x25, x4
        mov     x26, x1
        mov     x9, x0
        mov     x0, x2
        mov     x1, x3
        mov     x2, x4
        blr     x9
        mov     x0, x25
        mov     x1, x26
        call    184                     // sigreturn
        brk     #1

count:  ldr     w9, [x20]
        add     w9, w9, #1
        str     w9, [x20]
        str     w0, [x20, #4]
        ldr     w9, [x1, #12]
        str     w9, [x20, #8]
        fmov    d8, #1.0
        mov     x22, #0
        ret

skip:   ldr     x9, [x1, #24]           // si_addr
        str     x9, [x20, #16]
        ldr     x9, [x2, #48]           // the machine context
        ldr     x10, [x9, #272]         // pc: behind 16 bytes, x0..x28, fp, lr and sp
        add     x10, x10, #4
        str     x10, [x9, #272]
        ret
        .ltorg

        .data
        .balign 16
seen:   .space  32
action: .space  32
timer:  .quad   0, 0, 0, 20000
set:    .word   0
status: .word   0