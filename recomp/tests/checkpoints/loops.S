// SPDX-License-Identifier: GPL-3.0-or-later
.text
.global spin
.type spin, %function
spin:
    b spin
.size spin, .-spin

.global count_loop
.type count_loop, %function
count_loop:
    add x0, x0, #1
    b count_loop
.size count_loop, .-count_loop

.global cross_a
.type cross_a, %function
cross_a:
    b cross_b
.size cross_a, .-cross_a
.global cross_b
.type cross_b, %function
cross_b:
    b cross_a
.size cross_b, .-cross_b

.global call_loop
.type call_loop, %function
call_loop:
    bl leaf
    b call_loop
.size call_loop, .-call_loop
.type leaf, %function
leaf:
    ret
.size leaf, .-leaf

.global straight
.type straight, %function
straight:
    .rept 193
    add x0, x0, #1
    .endr
    ret
.size straight, .-straight

.global conditional
.type conditional, %function
conditional:
    add x0, x0, #1
    cmp x0, #1
    b.hi conditional
    b conditional
.size conditional, .-conditional
