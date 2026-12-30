// SPDX-License-Identifier: GPL-3.0-or-later

// Files below the root directory: contents, positions across fork(), links, mapping, pipes.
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
        .macro  lock command, type, start, length       // fcntl of x20: 1 read, 2 none, 3 write
        addr    x2, buffer
        mov     x9, \start
        mov     x10, \length
        mov     w11, \type
        stp     x9, x10, [x2]
        str     wzr, [x2, #16]
        str     w11, [x2, #20]
        mov     x0, x20
        mov     x1, \command
        call    #92
        .endm
        .macro  expect_error value
        b.cc    fail
        cmp     x0, \value
        b.ne    fail
        .endm

        .text
        .globl  _start
_start: // Clean up after an earlier run; errors do not matter.
        addr    x0, inner
        call    #10
        addr    x0, link
        call    #10
        addr    x0, dir
        call    #137

        check   #1                      // mkdir, and again: EEXIST
        addr    x0, dir
        mov     x1, #0755
        call    #136
        b.cs    fail
        addr    x0, dir
        call    #136
        expect_error #17

        check   #2                      // open without O_CREAT: ENOENT
        addr    x0, inner
        mov     x1, #0
        call    #5
        expect_error #2

        check   #3                      // O_RDWR | O_CREAT | O_EXCL
        addr    x0, inner
        mov     x1, #0xa02
        mov     x2, #0644
        call    #5
        b.cs    fail
        mov     x20, x0
        addr    x0, inner
        mov     x1, #0xa02
        call    #5
        expect_error #17

        check   #4
        mov     x0, x20
        addr    x1, text
        mov     x2, #12
        call    #4
        b.cs    fail
        cmp     x0, #12
        b.ne    fail

        check   #5                      // a symbolic link to the directory leads to the file
        addr    x0, link_target
        addr    x1, link
        call    #57
        b.cs    fail
        addr    x0, through_link
        addr    x1, buffer
        call    #338                    // stat64
        b.cs    fail
        addr    x9, buffer
        ldr     x10, [x9, #96]          // st_size
        cmp     x10, #12
        b.ne    fail
        ldrh    w10, [x9, #4]           // st_mode
        and     w10, w10, #0170000
        mov     w11, #0100000
        cmp     w10, w11
        b.ne    fail

        check   #6                      // lstat64 sees the link itself
        addr    x0, link
        addr    x1, buffer
        call    #340
        b.cs    fail
        addr    x9, buffer
        ldrh    w10, [x9, #4]
        and     w10, w10, #0170000
        mov     w11, #0120000
        cmp     w10, w11
        b.ne    fail

        check   #7                      // ".." stops at the root
        addr    x0, above
        addr    x1, buffer
        call    #338
        b.cs    fail

        check   #8                      // a file is no directory: ENOTDIR
        addr    x0, below_file
        addr    x1, buffer
        call    #338
        expect_error #20

        check   #9                      // pread does not move the position
        mov     x0, x20
        addr    x1, buffer
        mov     x2, #4
        mov     x3, #4
        call    #153
        b.cs    fail
        addr    x9, buffer
        ldr     w10, [x9]
        addr    x9, text
        ldr     w11, [x9, #4]
        cmp     w10, w11
        b.ne    fail
        mov     x0, x20
        mov     x1, #0
        mov     x2, #1
        call    #199                    // lseek(fd, 0, SEEK_CUR)
        cmp     x0, #12
        b.ne    fail

        check   #10                     // the child moves the position the parent sees
        mov     x0, x20
        mov     x1, #0
        mov     x2, #0
        call    #199
        b.cs    fail
        call    #42                     // pipe
        b.cs    fail
        mov     x21, x0
        mov     x22, x1
        call    #2                      // fork
        b.cs    fail
        cbnz    x1, child
        mov     x23, x0
        mov     x0, x22
        call    #6
        check   #11
        mov     x0, x21
        addr    x1, buffer
        mov     x2, #16
        call    #3                      // read from the pipe
        b.cs    fail
        cmp     x0, #5
        b.ne    fail
        mov     x0, x21
        addr    x1, buffer
        mov     x2, #16
        call    #3                      // end of file once the child is gone
        b.cs    fail
        cbnz    x0, fail
        mov     x0, x23
        addr    x1, buffer
        mov     x2, #0
        mov     x3, #0
        call    #7                      // wait4
        b.cs    fail
        addr    x9, buffer
        ldr     w10, [x9]
        cbnz    w10, fail
        check   #12
        mov     x0, x20
        mov     x1, #0
        mov     x2, #1
        call    #199
        cmp     x0, #5
        b.ne    fail

        check   #13                     // a private mapping; what lies past the end is zero
        mov     x0, #0
        mov     x1, #0x4000
        mov     x2, #3
        mov     x3, #2
        mov     x4, x20
        mov     x5, #0
        call    #197
        b.cs    fail
        ldr     w10, [x0, #8]
        addr    x9, text
        ldr     w11, [x9, #8]
        cmp     w10, w11
        b.ne    fail
        ldr     w10, [x0, #12]
        cbnz    w10, fail
        str     wzr, [x0]

        check   #17                     // two locks of the process keep an open file out
        lock    #8, #3, #100, #1
        b.cs    fail
        lock    #8, #3, #101, #1
        b.cs    fail
        lock    #90, #1, #101, #1
        expect_error #35
        check   #18                     // and end together in one range that holds both
        lock    #8, #2, #100, #2
        b.cs    fail
        lock    #92, #3, #0, #0
        b.cs    fail
        addr    x9, buffer
        ldrh    w10, [x9, #20]
        cmp     w10, #2
        b.ne    fail
        check   #19                     // the middle of a lock ends
        lock    #8, #3, #0, #0
        b.cs    fail
        lock    #8, #2, #10, #10
        b.cs    fail
        lock    #90, #3, #10, #10
        b.cs    fail
        lock    #92, #3, #15, #0
        b.cs    fail
        addr    x9, buffer
        ldr     x10, [x9]
        cmp     x10, #20
        b.ne    fail
        lock    #90, #2, #0, #0
        b.cs    fail
        check   #20                     // any close of the file ends what the process holds
        addr    x0, inner
        mov     x1, #0
        call    #5
        b.cs    fail
        call    #6
        b.cs    fail
        lock    #92, #3, #0, #0
        b.cs    fail
        addr    x9, buffer
        ldrh    w10, [x9, #20]
        cmp     w10, #2
        b.ne    fail

        check   #14                     // closed: EBADF
        mov     x0, x20
        call    #6
        b.cs    fail
        mov     x0, x20
        call    #6
        expect_error #9

        check   #16                     // the BSD flags are kept: UF_DATAVAULT; the mode stays
        addr    x0, dir
        mov     x1, #0x80
        call    #34
        b.cs    fail
        addr    x0, dir
        addr    x1, buffer
        call    #338
        b.cs    fail
        addr    x9, buffer
        ldr     w10, [x9, #116]
        cmp     w10, #0x80
        b.ne    fail
        ldrh    w10, [x9, #4]
        mov     w11, #0x41ED            // a directory, 0755
        cmp     w10, w11
        b.ne    fail

        check   #21                     // fstat64 of a file that is open to write only
        addr    x0, inner
        mov     x1, #1
        call    #5
        b.cs    fail
        mov     x20, x0
        addr    x1, buffer
        call    #339
        b.cs    fail
        addr    x9, buffer
        ldr     x10, [x9, #96]
        cmp     x10, #12
        b.ne    fail
        mov     x0, x20
        call    #6
        b.cs    fail

        check   #22                     // fclonefileat gives an open file without a name one again
        addr    x0, inner
        mov     x1, #2
        call    #5
        b.cs    fail
        mov     x20, x0
        addr    x0, inner
        call    #10
        b.cs    fail
        mov     x0, x20
        mov     x1, #-2
        addr    x2, inner
        mov     x3, #0
        call    #517
        b.cs    fail
        mov     x0, x20
        call    #6
        b.cs    fail
        addr    x0, inner
        addr    x1, buffer
        call    #338
        b.cs    fail
        addr    x9, buffer
        ldr     x10, [x9, #96]
        cmp     x10, #12
        b.ne    fail

        check   #23                     // pipe2: O_NONBLOCK and O_CLOEXEC hold, other flags are EINVAL
        mov     x0, #0
        mov     x1, #1
        call    #148
        expect_error #22
        mov     x0, #0
        mov     x1, #0x1000000
        add     x1, x1, #4
        call    #148
        b.cs    fail
        mov     x20, x0
        mov     x21, x1
        addr    x1, buffer
        mov     x2, #1
        call    #3                      // nothing to read: EAGAIN
        expect_error #35
        mov     x0, x20
        mov     x1, #1
        call    #92                     // F_GETFD
        b.cs    fail
        cmp     x0, #1
        b.ne    fail
        mov     x0, x20
        call    #6
        mov     x0, x21
        call    #6

        check   #24                     // what a directory holds; other operations are ENOTSUP
        addr    x2, statistics
        mov     w9, #1
        str     w9, [x2]
        addr    x0, dir
        ldr     x1, =0xC1104A71
        mov     x3, #0
        call    #242                    // fsctl
        expect_error #45
        addr    x2, statistics
        mov     w9, #3
        str     w9, [x2]
        addr    x0, dir
        ldr     x1, =0xC1104A71
        mov     x3, #0
        call    #242
        b.cs    fail
        addr    x9, statistics
        ldr     x10, [x9, #0x38]        // the one file in it
        cmp     x10, #1
        b.ne    fail
        ldr     x10, [x9, #0x8]
        cmp     x10, #4
        b.ne    fail
        ldr     x10, [x9, #0x40]
        cbz     x10, fail
        ldr     x20, [x9, #0x20]
        addr    x0, dir
        addr    x1, buffer
        call    #338
        b.cs    fail
        addr    x9, buffer
        ldr     x10, [x9, #8]           // st_ino
        cmp     x10, x20
        b.ne    fail
        addr    x0, dir
        call    #137
        expect_error #66
        addr    x0, inner
        call    #10
        b.cs    fail
        addr    x0, link
        call    #10
        b.cs    fail
        addr    x0, dir
        call    #137
        b.cs    fail
        mov     x19, #0
fail:   mov     x0, x19
        call    #1
        brk     #0

child:  check   #101
        mov     x0, x20
        addr    x1, buffer
        mov     x2, #5
        call    #3
        b.cs    fail
        cmp     x0, #5
        b.ne    fail
        check   #102
        mov     x0, x22
        addr    x1, buffer
        mov     x2, #5
        call    #4
        b.cs    fail
        mov     x19, #0
        b       fail

        .ltorg

        .data
text:   .ascii  "hello files\n"
dir:    .asciz  "/test:dir"             // ':' is not allowed in a Windows name
inner:  .asciz  "/test:dir/inner"
link:   .asciz  "/link"
link_target:
        .asciz  "test:dir"
through_link:
        .asciz  "/link/./inner"
above:  .asciz  "/../../../test:dir/../../link/inner"
below_file:
        .asciz  "/test:dir/inner/x"
        .balign 16
buffer: .space  160
statistics:
        .space  272
