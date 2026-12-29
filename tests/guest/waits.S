// SPDX-License-Identifier: GPL-3.0-or-later

// Waits until it is ended from outside: poll() of nothing, without a limit. For tests/cli.ps1.
        .text
        .globl  _start
_start:
        mov     x0, #0
        mov     x1, #0
        mov     x2, #-1
        mov     x16, #230
        svc     #0x80
        b       _start
