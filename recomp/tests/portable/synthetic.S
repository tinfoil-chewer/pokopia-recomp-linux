// SPDX-License-Identifier: GPL-3.0-or-later
// Handwritten synthetic guest; x0 points at runner-owned memory, x2 at helper.
.text
.global test_main
.type test_main, %function
test_main:
    mov x19, x30
    bl helper
    ldr q0, [x0]
    movi v1.4s, #3
    add v0.4s, v0.4s, v1.4s
    str q0, [x0, #16]
    ldr s2, [x0, #32]
    fadd s2, s2, s2
    str s2, [x0, #36]
    add x3, x0, #48
1:
    ldaxp x4, x5, [x3]
    add x4, x4, #1
    add x5, x5, #2
    stlxp w6, x4, x5, [x3]
    cbnz w6, 1b
    mov x7, #5
    add x8, x0, #64
    ldaddal x7, x9, [x8]
    blr x2
    yield
    mov x30, x19
    ret
.size test_main, .-test_main

.balign 256
.type helper, %function
helper:
    add x1, x1, #7
    ret
.size helper, .-helper
