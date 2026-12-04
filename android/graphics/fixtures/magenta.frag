// SPDX-License-Identifier: GPL-3.0-or-later
#version 450
layout(std140, set = 0, binding = 1) uniform DriverConstants {
    vec4 values[4096];
} fp_c0;
layout(std140, set = 0, binding = 4) uniform BoundUniform {
    vec4 values[4096];
} fp_c3;
layout(location = 0) out vec4 colour;
void main() {
    bool valid = fp_c0.values[97].x == 64.0
        && all(equal(fp_c0.values[4095], vec4(0.0)))
        && fp_c3.values[0].x == 0.25 && fp_c3.values[4095].w == 0.75;
    colour = valid ? vec4(1.0, 0.0, 1.0, 1.0) : vec4(0.0, 1.0, 0.0, 1.0);
}
