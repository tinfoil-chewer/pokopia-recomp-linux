// SPDX-License-Identifier: GPL-3.0-or-later
.text
.global test_main
.type test_main, %function
test_main:
    mov x20, x0
    svc #0x70
    str w0, [x20, #8]
    cbnz x0, 1f
    ldr w1, [x20]
    add w1, w1, #41
    str w1, [x20, #4]
1:
    ret
.size test_main, .-test_main

.balign 256
.type exit_guest, %function
exit_guest:
    mov w1, #7
    str w1, [x0, #4]
    svc #0x71
    mov w1, #99
    str w1, [x0, #4]
    ret
.size exit_guest, .-exit_guest

.section .tdata,"awT",%progbits
.balign 16
    .word 0x12345678
.section .tbss,"awT",%nobits
    .zero 12
