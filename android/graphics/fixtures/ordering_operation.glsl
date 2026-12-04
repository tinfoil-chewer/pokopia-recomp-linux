// SPDX-License-Identifier: GPL-3.0-or-later
layout(location = 0) flat in uint primitive;
#ifndef NVN_ORDERING
layout(push_constant) uniform Operation { uint packed; uint variant; } operation;
#endif
uint update_value(uint previous) {
#ifdef NVN_ORDERING
    uint key = primitive;
#ifdef NVN_ORDERING_BITWISE
    uint variant = 1u;
#else
    uint variant = 0u;
#endif
#else
    uint key = (operation.packed >> (4u * primitive)) & 15u;
    uint variant = operation.variant;
#endif
    if (variant == 0u)
        return (previous ^ (0x9e3779b9u + key)) * (2u * key + 3u) + key;
    if ((key & 3u) == 0u) return (previous << 3u) | (previous >> 29u);
    if ((key & 3u) == 1u) return previous ^ (0x76543210u + key);
    if ((key & 3u) == 2u) return previous * (key + 1u) + 17u;
    return (previous & 0x0fffffffu) | (key << 28u);
}
