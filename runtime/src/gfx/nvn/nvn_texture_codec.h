// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include <cstddef>
#include <cstdint>
#include <volk.h>

namespace nxrt::nvn::be {
#ifdef NXRT_PORTABLE_TEXTURE_CODEC
inline constexpr bool kTextureBc7Encoder = false;
VkFormat portable_texture_format(VkFormat compressed);
bool portable_decode_bc(VkFormat format, uint32_t width, uint32_t height, const void* input, size_t size,
                        void* output, size_t capacity);
#else
inline constexpr bool kTextureBc7Encoder = true;
#endif
}
