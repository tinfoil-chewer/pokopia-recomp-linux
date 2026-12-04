// SPDX-License-Identifier: GPL-3.0-or-later
#version 450
#ifndef NO_INTERLOCK
#extension GL_ARB_fragment_shader_interlock : require
#endif
#extension GL_GOOGLE_include_directive : require
#include "ordering_operation.glsl"
#ifndef NO_INTERLOCK
layout(pixel_interlock_ordered) in;
#endif
layout(set = 0, binding = 0, std430) coherent buffer Pixels { uint values[]; } pixels;
layout(location = 0) out uint color;
void main() {
#ifdef NO_INTERLOCK
    uint index = 0u;
#else
    uint index = uint(gl_FragCoord.y) * 32u + uint(gl_FragCoord.x);
#endif
#ifndef NO_INTERLOCK
    beginInvocationInterlockARB();
#endif
    uint next = update_value(pixels.values[index]);
    pixels.values[index] = next;
#ifndef NO_INTERLOCK
    endInvocationInterlockARB();
#endif
    color = next;
}
