// SPDX-License-Identifier: GPL-3.0-or-later
#version 450
layout(location = 0) in float key;
layout(location = 0) flat out uint primitive;
void main() {
    vec2 corners[3] = vec2[](vec2(-1, -1), vec2(3, -1), vec2(-1, 3));
    gl_Position = vec4(corners[gl_VertexIndex % 3], 0, 1);
    primitive = uint(key);
}
