// SPDX-License-Identifier: GPL-3.0-or-later
#version 450
layout(location = 0) in vec3 p0;
layout(location = 1) in vec3 p1;
layout(location = 2) in vec3 p2;
layout(location = 3) in vec3 p3;
layout(location = 4) in vec3 p4;
layout(location = 5) in vec3 p5;
layout(location = 6) in vec3 p6;
layout(location = 7) in vec3 p7;
layout(location = 8) in vec3 p8;
layout(location = 9) in vec3 p9;
layout(location = 10) in vec3 p10;
layout(location = 11) in vec3 p11;
layout(location = 12) in vec3 p12;
layout(location = 13) in vec3 p13;
layout(location = 14) in vec3 p14;
layout(location = 15) in vec3 p15;
layout(location = 16) in vec3 p16;
layout(location = 17) in vec3 p17;
layout(location = 18) in vec3 p18;
layout(location = 19) in vec3 p19;
layout(location = 20) in vec3 p20;
layout(location = 21) in vec3 p21;
layout(location = 22) in vec3 p22;
layout(location = 23) in vec3 p23;
layout(location = 24) in vec3 p24;
layout(location = 25) in vec3 p25;
layout(location = 26) in vec3 p26;
layout(location = 27) in vec3 p27;
layout(location = 28) in vec3 p28;
layout(location = 29) in vec3 p29;
layout(location = 30) in vec3 p30;
layout(location = 31) in vec3 p31;
void main() {
    bool valid = p0.x == 1 && p1.x == 2 && p2.x == 3 && p3.x == 4 &&
        p4.x == 5 && p5.x == 6 && p6.x == 7 && p7.x == 8 &&
        p8.x == 9 && p9.x == 10 && p10.x == 11 && p11.x == 12 &&
        p12.x == 13 && p13.x == 14 && p14.x == 15 && p15.x == 16 &&
        p16.x == 17 && p17.x == 18 && p18.x == 19 && p19.x == 20 &&
        p20.x == 21 && p21.x == 22 && p22.x == 23 && p23.x == 24 &&
        p24.x == 25 && p25.x == 26 && p26.x == 27 && p27.x == 28 &&
        p28.x == 29 && p29.x == 30 && p30.x == 31;
    gl_Position = valid ? vec4(p31, 1.0) : vec4(2.0, 2.0, 0.0, 1.0);
}
