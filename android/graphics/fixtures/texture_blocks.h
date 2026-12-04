// SPDX-License-Identifier: GPL-3.0-or-later
// Owned, hand-packed blocks. No extracted textures or third-party image corpus.
#pragma once
#include <array>
#include <cstdint>
#include <vector>
#include <volk.h>

namespace codec_fixture {
using Block = std::array<uint8_t, 16>;
inline Block astc_color(std::array<uint8_t, 4> color) {
    Block block{0xfc, 0xfd, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff};
    for (int c = 0; c < 4; ++c) block[8 + c * 2] = block[9 + c * 2] = color[c];
    return block;
}
struct Bits {
    Block block{};
    unsigned at = 0;
    void put(unsigned value, unsigned count) {
        for (unsigned i = 0; i < count; ++i, ++at) block[at / 8] |= ((value >> i) & 1) << (at % 8);
    }
};
inline Block bc7_gradient() {
    Bits b;
    b.put(64, 7); // mode 6, two RGBA endpoints, common endpoint p-bits
    for (unsigned c : {127, 0, 0, 127, 0, 0, 127, 127}) b.put(c, 7);
    b.put(1, 1); b.put(1, 1);
    b.put(0, 3); // anchor omits the high index bit
    for (unsigned i = 1; i < 16; ++i) b.put(i, 4);
    return b.block;
}
inline Block bc6(bool sign) {
    Bits b;
    b.put(3, 5); // mode 11, explicit 10-bit RGB endpoints, no delta transform
    for (int endpoint = 0; endpoint < 2; ++endpoint)
        for (unsigned c : (sign ? std::array<unsigned, 3>{513, 511, 0}
                               : std::array<unsigned, 3>{495, 1023, 0})) b.put(c, 10);
    return b.block; // every selector is endpoint zero
}
struct Fixture {
    const char* name;
    VkFormat format;
    Block block;
    uint32_t bytes;
    std::array<float, 4> value;
    const uint8_t* pixels = nullptr;
};
inline std::vector<Fixture> bcn() {
    Block red{0x00, 0xf8, 0, 0}; // RGB565 red, all selectors zero
    Block transparent{0, 0, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff}; // selector 3 in three-color mode
    Block alpha_red{};
    for (int i = 0; i < 8; ++i) alpha_red[i] = 0x88;
    for (int i = 0; i < 8; ++i) alpha_red[8 + i] = red[i];
    Block bc3{};
    bc3[0] = 64;
    for (int i = 0; i < 8; ++i) bc3[8 + i] = red[i];
    Block bc4{255, 0}, bc4s{128, 127}, bc5{255, 0}, bc5s{128, 127};
    bc5[8] = 64; bc5s[8] = 127;
    return {
        {"BC1 RGB", VK_FORMAT_BC1_RGB_UNORM_BLOCK, red, 8, {1, 0, 0, 1}},
        {"BC1 RGBA", VK_FORMAT_BC1_RGBA_SRGB_BLOCK, red, 8, {1, 0, 0, 1}},
        {"BC1 RGB three-color", VK_FORMAT_BC1_RGB_UNORM_BLOCK, transparent, 8, {0, 0, 0, 1}},
        {"BC1 RGBA transparency", VK_FORMAT_BC1_RGBA_UNORM_BLOCK, transparent, 8, {0, 0, 0, 0}},
        {"BC2 alpha", VK_FORMAT_BC2_UNORM_BLOCK, alpha_red, 16, {1, 0, 0, 136.0f / 255}},
        {"BC3 alpha", VK_FORMAT_BC3_SRGB_BLOCK, bc3, 16, {1, 0, 0, 64.0f / 255}},
        {"BC4", VK_FORMAT_BC4_UNORM_BLOCK, bc4, 8, {1, 0, 0, 1}},
        {"BC4 signed", VK_FORMAT_BC4_SNORM_BLOCK, bc4s, 8, {-1, 0, 0, 1}},
        {"BC5", VK_FORMAT_BC5_UNORM_BLOCK, bc5, 16, {1, 64.0f / 255, 0, 1}},
        {"BC5 signed", VK_FORMAT_BC5_SNORM_BLOCK, bc5s, 16, {-1, 1, 0, 1}},
        {"BC6 unsigned HDR", VK_FORMAT_BC6H_UFLOAT_BLOCK, bc6(false), 16, {1, 65504, 0, 1}},
        {"BC6 signed HDR", VK_FORMAT_BC6H_SFLOAT_BLOCK, bc6(true), 16, {-65504, 65504, 0, 1}},
        {"BC7 gradient", VK_FORMAT_BC7_UNORM_BLOCK, bc7_gradient(), 16, {}},
    };
}
inline std::array<float, 4> expected(const Fixture& f, uint32_t x, uint32_t y) {
    if (f.pixels) {
        const auto* p = f.pixels + ((y % 4) * 4 + x % 4) * 4;
        return {p[0] / 255.0f, p[1] / 255.0f, p[2] / 255.0f, p[3] / 255.0f};
    }
    if (f.format != VK_FORMAT_BC7_UNORM_BLOCK) return f.value;
    constexpr int weights[] = {0, 4, 9, 13, 17, 21, 26, 30, 34, 38, 43, 47, 51, 55, 60, 64};
    const int weight = weights[(y % 4) * 4 + x % 4];
    return {float((255 * (64 - weight) + weight + 32) >> 6) / 255,
            float((64 - weight + 255 * weight + 32) >> 6) / 255, 1.0f / 255, 1};
}
}
