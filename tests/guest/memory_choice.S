// SPDX-License-Identifier: GPL-3.0-or-later

// Its root has a file "memory" beside it that says 5: the commpage must tell of 5 GB. More would fail
// on a computer with 8 GB, as a system is never told of more than the computer has.
.globl _start
_start:
  movz x1, #0xC038
  movk x1, #0xFFFF, lsl #16
  movk x1, #0xF, lsl #32
  ldr x2, [x1]
  mov x3, #5
  lsl x3, x3, #30
  cmp x2, x3
  cset w0, ne
  mov x16, #1
  svc #0x80
