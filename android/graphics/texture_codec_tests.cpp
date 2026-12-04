// SPDX-License-Identifier: GPL-3.0-or-later
#include "astc2bc7.h"
#include "nvn_texture_codec.h"
#include "fixtures/texture_blocks.h"
#include "fixtures/texture_astc_gradient.h"
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <limits>
#include <vector>

using namespace nxrt::nvn::be;
int main() {
    if (a2b_init(nullptr) != A2B_OK) return 1;
    const auto block = codec_fixture::astc_color({17, 85, 153, 221});
    constexpr uint32_t footprints[][2] = {{4,4},{5,4},{5,5},{6,5},{6,6},{8,5},{8,6},{8,8},
                                        {10,5},{10,6},{10,8},{10,10},{12,10},{12,12}};
    for (auto& f : footprints) for (auto profile : {A2B_ASTC_UNORM, A2B_ASTC_SRGB}) {
        a2b_input in{profile, f[0] + 1, f[1] + 2, f[0], f[1]};
        std::vector<uint8_t> compressed(64), output(size_t(in.width) * in.height * 4 + 8, 0x55);
        for (int i = 0; i < 4; ++i) std::memcpy(compressed.data() + i * 16, block.data(), 16);
        if (a2b_decode_astc_rgba8(&in, compressed.data(), compressed.size(), 2, output.data() + 4, nullptr) != A2B_OK) return 1;
        const uint8_t expected[] = {17, 85, 153, 221};
        for (size_t i = 4; i < output.size() - 4; ++i)
            if (output[i] != expected[(i - 4) % 4]) return std::fprintf(stderr, "FAIL: ASTC %ux%u profile %d\n", f[0], f[1], profile), 1;
        if (!std::all_of(output.begin(), output.begin() + 4, [](auto b) { return b == 0x55; }) ||
            !std::all_of(output.end() - 4, output.end(), [](auto b) { return b == 0x55; })) return 1;
        std::fill(output.begin(), output.end(), 0x55);
        if (a2b_decode_astc_rgba8(&in, compressed.data(), compressed.size() - 1, 1, output.data(), nullptr) != A2B_ERR_SIZE ||
            !std::all_of(output.begin(), output.end(), [](auto b) { return b == 0x55; })) return 1;
    }
    a2b_input invalid{A2B_ASTC_UNORM, 4, 4, 7, 7};
    uint8_t output[64]{};
    if (a2b_astc_size(4, 4, 7, 7) ||
        a2b_decode_astc_rgba8(&invalid, block.data(), 16, 1, output, nullptr) != A2B_ERR_UNSUPPORTED) return 1;
    invalid = {A2B_ASTC_UNORM, UINT32_MAX, UINT32_MAX, 4, 4};
    if (a2b_decode_astc_rgba8(&invalid, block.data(), 16, 1, output, nullptr) != A2B_ERR_SIZE) return 1;
    for (auto profile : {A2B_ASTC_UNORM, A2B_ASTC_SRGB}) {
        const auto& compressed = profile == A2B_ASTC_UNORM ? codec_fixture::astc_linear_block : codec_fixture::astc_srgb_block;
        const auto& expected = profile == A2B_ASTC_UNORM ? codec_fixture::astc_linear_pixels : codec_fixture::astc_srgb_pixels;
        const a2b_input in{profile, 4, 4, 4, 4};
        if (a2b_decode_astc_rgba8(&in, compressed.data(), compressed.size(), 1, output, nullptr) != A2B_OK ||
            !std::equal(expected.begin(), expected.end(), output)) return 1;
    }
    for (const auto& fixture : codec_fixture::bcn()) {
        constexpr uint32_t w = 5, h = 7; // partial blocks in both axes; unaligned input/output
        const bool wide = portable_texture_format(fixture.format) == VK_FORMAT_R32G32B32A32_SFLOAT;
        const size_t bpp = wide ? 16 : 4;
        std::vector<uint8_t> compressed(4 * fixture.bytes + 1), decoded(w * h * bpp + 2, 0x55);
        for (int i = 0; i < 4; ++i) std::memcpy(compressed.data() + 1 + i * fixture.bytes, fixture.block.data(), fixture.bytes);
        if (!portable_decode_bc(fixture.format, w, h, compressed.data() + 1, compressed.size() - 1,
                                decoded.data() + 1, decoded.size() - 2)) return 1;
        for (uint32_t y = 0; y < h; ++y) for (uint32_t x = 0; x < w; ++x) {
            const auto expected = codec_fixture::expected(fixture, x, y);
            for (int c = 0; c < 4; ++c) {
                const size_t index = (y * w + x) * 4 + c;
                float actual;
                if (wide) std::memcpy(&actual, decoded.data() + 1 + index * 4, 4);
                else actual = decoded[1 + index] / 255.0f;
                if (std::abs(actual - expected[c]) > 0.00001f)
                    return std::fprintf(stderr, "FAIL: %s (%u,%u) channel %d: %g != %g\n",
                                        fixture.name, x, y, c, actual, expected[c]), 1;
            }
        }
        if (decoded.front() != 0x55 || decoded.back() != 0x55) return 1;
        std::fill(decoded.begin(), decoded.end(), 0x55);
        if (portable_decode_bc(fixture.format, w, h, compressed.data() + 1, compressed.size() - 2,
                               decoded.data() + 1, decoded.size() - 2) ||
            portable_decode_bc(fixture.format, w, h, compressed.data() + 1, compressed.size() - 1,
                               decoded.data() + 1, decoded.size() - 3) ||
            !std::all_of(decoded.begin(), decoded.end(), [](auto b) { return b == 0x55; })) return 1;
        std::printf("PASS: %s owned known-answer, odd extents, unaligned buffers and rejection\n", fixture.name);
    }
    std::puts("PASS: ASTC LDR/sRGB nonconstant known answers, all 14 footprints, odd extents, bounds and invalid inputs");
}
