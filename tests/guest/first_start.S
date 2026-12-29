// SPDX-License-Identifier: GPL-3.0-or-later

// Runs as the first program of a system that has not been started yet: the network settings are
// there. Takes them away again for the next run. Exits with 0, or with the number of the failed check.
        .arch armv8.5-a+lse

        .macro  call number
        mov     x16, \number
        svc     #0x80
        b.cs    fail
        .endm
        .macro  addr reg, name
        adrp    \reg, \name
        add     \reg, \reg, :lo12:\name
        .endm

        .text
        .globl  _start
_start: mov     x19, #1                 // open and read
        addr    x0, file
        mov     x1, #0
        call    #5
        mov     x20, x0
        addr    x1, buffer
        mov     x2, #64
        call    #3
        mov     x19, #2
        cmp     x0, #64
        b.ne    fail
        addr    x9, buffer
        ldr     w9, [x9]
        ldr     w10, =0x6d783f3c        // "<?xm"
        cmp     w9, w10
        b.ne    fail
        mov     x19, #3
        mov     x0, x20
        call    #6
        addr    x0, file
        call    #10
        addr    x0, folder
        call    #137
        mov     x19, #0
fail:   mov     x0, x19
        mov     x16, #1
        svc     #0x80
        brk     #0
        .ltorg

        .data
file:   .asciz  "/private/var/preferences/SystemConfiguration/preferences.plist"
folder: .asciz  "/private/var/preferences/SystemConfiguration"
        .balign 8
buffer: .space  64
