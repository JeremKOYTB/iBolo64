// SPDX-License-Identifier: GPL-3.0-or-later

// The camera service of iOS (it runs as /usr/libexec/cameracaptured, with the test picture on): the
// sizes, three pictures, a photo after the shutter, and the end. Exits with the number of the check
// that failed.
.equ kPicture, 1440 * 1080 * 3 / 2
.globl _start
_start:
  adrp x20, buffer
  add x20, x20, :lo12:buffer
  // 1: the device opens
  mov w28, #1
  adrp x0, name
  add x0, x0, :lo12:name
  mov x1, #2
  mov x2, #0
  mov x16, #5
  svc #0x80
  b.cs fail
  mov x19, x0
  // 2: the sizes
  mov w28, #2
  mov x22, #16
  bl read_all
  ldp w1, w2, [x20]
  cmp w1, #1440
  b.ne fail
  cmp w2, #1080
  b.ne fail
  ldp w3, w4, [x20, #8]
  cmp w3, w1
  ccmp w4, w2, #0, eq
  b.ne fail
  // 3: pictures, each later than the last
  mov w28, #3
  mov x24, #0
  mov x23, #3
1:
  bl picture
  cbnz w25, fail
  subs x23, x23, #1
  b.ne 1b
  // 4: the white square of the upright picture's top left is at the bottom left of the sensor's,
  // and the black bar of its right side at the top
  mov w28, #4
  mov w1, #1440
  mov w2, #1060
  mul w1, w1, w2
  add w1, w1, #40
  ldrb w1, [x20, x1]
  cmp w1, #235
  b.ne fail
  mov w1, #(1440 * 20 + 700)
  ldrb w1, [x20, x1]
  cmp w1, #16
  b.ne fail
  // 5: a photo soon follows the shutter
  mov w28, #5
  mov w1, #1
  strb w1, [x20]
  mov x0, x19
  mov x1, x20
  mov x2, #1
  mov x16, #4
  svc #0x80
  b.cs fail
  mov x23, #30
1:
  bl picture
  cbnz w25, 2f
  subs x23, x23, #1
  b.ne 1b
  b fail
2:
  // 6: only one
  mov w28, #6
  bl picture
  cbnz w25, fail
  // 7: it can be shut down
  mov w28, #7
  mov x0, x19
  mov x1, #2
  mov x16, #134
  svc #0x80
  b.cs fail
  mov w28, #0
fail:
  mov w0, w28
  mov x16, #1
  svc #0x80

// w25: the picture's kind
picture:
  mov x26, x30
  mov x22, #9
  bl read_all
  ldrb w25, [x20]
  ldur x1, [x20, #1]
  cmp x1, x24
  b.ls fail
  mov x24, x1
  movz x22, #(kPicture & 0xFFFF)
  movk x22, #(kPicture >> 16), lsl #16
  bl read_all
  ret x26

// x22 bytes to the buffer
read_all:
  mov x21, x20
1:
  mov x0, x19
  mov x1, x21
  mov x2, x22
  mov x16, #3
  svc #0x80
  b.cs fail
  cbz x0, fail
  add x21, x21, x0
  subs x22, x22, x0
  b.ne 1b
  ret

name: .asciz "/dev/idroid-camera-stream"
.bss
.balign 16384
buffer: .skip kPicture + 16384
