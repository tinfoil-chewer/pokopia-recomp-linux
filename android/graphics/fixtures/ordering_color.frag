// SPDX-License-Identifier: GPL-3.0-or-later
#version 450
#extension GL_GOOGLE_include_directive : require
#include "ordering_operation.glsl"
layout(input_attachment_index = 0, set = 0, binding = 0) uniform usubpassInput previous_color;
layout(location = 0) out uint color;
void main() {
    color = update_value(subpassLoad(previous_color).x);
}
