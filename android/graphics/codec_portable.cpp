// SPDX-License-Identifier: GPL-3.0-or-later
// Complete portable decoders; no Windows decoder DLL or x86 BC7 encoder.
#include "astc2bc7.h"
#include "nvn_texture_codec.h"
#include "astcenc.h"
#define BCDEC_IMPLEMENTATION
#define BCDEC_BC4BC5_PRECISE
#include "bcdec.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <cstring>
#include <limits>

static_assert(std::numeric_limits<char>::is_signed, "bcdec signed endpoints require -fsigned-char");

namespace {
a2b_status unavailable() {
    return A2B_ERR_UNSUPPORTED;
}
uint64_t block_bytes(uint32_t w, uint32_t h, uint32_t bw, uint32_t bh, uint32_t bytes) {
    if (!w || !h || !bw || !bh || !bytes) return 0;
    const uint64_t x = (uint64_t{w} + bw - 1) / bw, y = (uint64_t{h} + bh - 1) / bh;
    return x > std::numeric_limits<uint64_t>::max() / bytes / y ? 0 : x * y * bytes;
}
bool footprint(uint32_t w, uint32_t h) {
    constexpr uint8_t legal[][2] = {{4,4},{5,4},{5,5},{6,5},{6,6},{8,5},{8,6},
                                  {8,8},{10,5},{10,6},{10,8},{10,10},{12,10},{12,12}};
    for (auto& f : legal) if (w == f[0] && h == f[1]) return true;
    return false;
}
}

extern "C" {
a2b_status a2b_init(const char*) { return A2B_OK; }
const char* a2b_status_string(a2b_status status) {
    switch (status) {
        case A2B_OK: return "ok";
        case A2B_ERR_ARGS: return "bad arguments";
        case A2B_ERR_SIZE: return "buffer size does not match dimensions";
        case A2B_ERR_UNSUPPORTED: return "unsupported format or CPU BC7 encoding (use decoded pixels)";
        case A2B_ERR_NO_ASTC_LIB: return "ASTC decoder initialization failed";
        case A2B_ERR_DECODE: return "ASTC decode failed";
    }
    return "unknown codec error";
}
int a2b_is_astc(a2b_format f) { return f == A2B_ASTC_UNORM || f == A2B_ASTC_SRGB; }
int a2b_is_srgb(a2b_format f) {
    return f == A2B_ASTC_SRGB || f == A2B_BC1_SRGB || f == A2B_BC2_SRGB || f == A2B_BC3_SRGB || f == A2B_BC7_SRGB;
}
uint32_t a2b_bcn_block_bytes(a2b_format f) {
    switch (f) {
        case A2B_BC1_UNORM: case A2B_BC1_SRGB: case A2B_BC4_UNORM: case A2B_BC4_SNORM: return 8;
        case A2B_BC2_UNORM: case A2B_BC2_SRGB: case A2B_BC3_UNORM: case A2B_BC3_SRGB:
        case A2B_BC5_UNORM: case A2B_BC5_SNORM: case A2B_BC6H_UF16: case A2B_BC6H_SF16:
        case A2B_BC7_UNORM: case A2B_BC7_SRGB: return 16;
        default: return 0;
    }
}
uint64_t a2b_astc_size(uint32_t w, uint32_t h, uint32_t bw, uint32_t bh) {
    if (!footprint(bw, bh)) return 0;
    return block_bytes(w, h, bw, bh, 16);
}
uint64_t a2b_output_size(const a2b_input* input) {
    return input ? block_bytes(input->width, input->height, 4, 4,
                               a2b_is_astc(input->format) ? 16 : a2b_bcn_block_bytes(input->format)) : 0;
}
a2b_status a2b_transcode(const a2b_input* input, const void* data, size_t size, const a2b_options*,
                         a2b_format* format, void* output, size_t capacity, a2b_stats* stats) {
    if (!input || !data || !output) return A2B_ERR_ARGS;
    if (a2b_is_astc(input->format)) return unavailable();
    const uint64_t required = a2b_output_size(input);
    if (!required) return A2B_ERR_UNSUPPORTED;
    if (size != required || capacity < required) return A2B_ERR_SIZE;
    std::memcpy(output, data, size);
    if (format) *format = input->format;
    if (stats) *stats = {};
    return A2B_OK;
}
a2b_status a2b_decode_astc_rgba8(const a2b_input* in, const void* data, size_t size, int,
                               uint8_t* rgba, a2b_stats* stats) {
    if (!in || !data || !rgba || !in->width || !in->height) return A2B_ERR_ARGS;
    if (!a2b_is_astc(in->format) || !footprint(in->block_w, in->block_h)) return A2B_ERR_UNSUPPORTED;
    const uint64_t required = a2b_astc_size(in->width, in->height, in->block_w, in->block_h);
    if (!required || size != required ||
        uint64_t{in->width} * in->height > std::numeric_limits<size_t>::max() / 4) return A2B_ERR_SIZE;
    const auto start = std::chrono::steady_clock::now();
    astcenc_config config{};
    const auto profile = a2b_is_srgb(in->format) ? ASTCENC_PRF_LDR_SRGB : ASTCENC_PRF_LDR;
    if (astcenc_config_init(profile, in->block_w, in->block_h, 1, ASTCENC_PRE_FASTEST,
                           ASTCENC_FLG_DECOMPRESS_ONLY, &config) != ASTCENC_SUCCESS)
        return A2B_ERR_NO_ASTC_LIB;
    astcenc_context* context = nullptr;
    if (astcenc_context_alloc(&config, 1, &context, nullptr) != ASTCENC_SUCCESS) return A2B_ERR_NO_ASTC_LIB;
    void* slices[] = {rgba};
    astcenc_image image{in->width, in->height, 1, ASTCENC_TYPE_U8, slices};
    const astcenc_swizzle swizzle{ASTCENC_SWZ_R, ASTCENC_SWZ_G, ASTCENC_SWZ_B, ASTCENC_SWZ_A};
    const auto result = astcenc_decompress_image(context, static_cast<const uint8_t*>(data), size, &image, &swizzle, 0);
    astcenc_context_free(context);
    if (stats) {
        *stats = {};
        stats->decode_seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
        stats->astc_isa = "portable";
    }
    return result == ASTCENC_SUCCESS ? A2B_OK : A2B_ERR_DECODE;
}
a2b_status a2b_encode_bc7(uint32_t, uint32_t, const uint8_t*, const a2b_options*, void*, size_t, a2b_stats*) { return unavailable(); }
}

namespace nxrt::nvn::be {
VkFormat portable_texture_format(VkFormat format) {
    if (format >= VK_FORMAT_ASTC_4x4_UNORM_BLOCK && format <= VK_FORMAT_ASTC_12x12_SRGB_BLOCK)
        return ((format - VK_FORMAT_ASTC_4x4_UNORM_BLOCK) & 1) ? VK_FORMAT_R8G8B8A8_SRGB : VK_FORMAT_R8G8B8A8_UNORM;
    switch (format) {
        case VK_FORMAT_BC1_RGB_UNORM_BLOCK: case VK_FORMAT_BC1_RGBA_UNORM_BLOCK:
        case VK_FORMAT_BC2_UNORM_BLOCK: case VK_FORMAT_BC3_UNORM_BLOCK: case VK_FORMAT_BC7_UNORM_BLOCK:
            return VK_FORMAT_R8G8B8A8_UNORM;
        case VK_FORMAT_BC1_RGB_SRGB_BLOCK: case VK_FORMAT_BC1_RGBA_SRGB_BLOCK:
        case VK_FORMAT_BC2_SRGB_BLOCK: case VK_FORMAT_BC3_SRGB_BLOCK: case VK_FORMAT_BC7_SRGB_BLOCK:
            return VK_FORMAT_R8G8B8A8_SRGB;
        case VK_FORMAT_BC4_UNORM_BLOCK: case VK_FORMAT_BC4_SNORM_BLOCK:
        case VK_FORMAT_BC5_UNORM_BLOCK: case VK_FORMAT_BC5_SNORM_BLOCK:
        case VK_FORMAT_BC6H_UFLOAT_BLOCK: case VK_FORMAT_BC6H_SFLOAT_BLOCK:
            return VK_FORMAT_R32G32B32A32_SFLOAT;
        default: return VK_FORMAT_UNDEFINED;
    }
}

bool portable_decode_bc(VkFormat format, uint32_t w, uint32_t h, const void* input, size_t size,
                        void* output, size_t capacity) {
    const VkFormat decoded = portable_texture_format(format);
    if (!input || !output || !w || !h || decoded == VK_FORMAT_UNDEFINED ||
        format < VK_FORMAT_BC1_RGB_UNORM_BLOCK || format > VK_FORMAT_BC7_SRGB_BLOCK) return false;
    const bool wide = decoded == VK_FORMAT_R32G32B32A32_SFLOAT;
    const uint32_t bpp = wide ? 16 : 4;
    const uint32_t bpb = (format <= VK_FORMAT_BC1_RGBA_SRGB_BLOCK ||
                         format == VK_FORMAT_BC4_UNORM_BLOCK || format == VK_FORMAT_BC4_SNORM_BLOCK) ? 8 : 16;
    if (uint64_t{w} * h > std::numeric_limits<size_t>::max() / bpp ||
        capacity < uint64_t{w} * h * bpp || size != block_bytes(w, h, 4, 4, bpb)) return false;
    auto* dst = static_cast<uint8_t*>(output);
    auto* src = static_cast<const uint8_t*>(input);
    for (uint32_t by = 0; by < (uint64_t{h} + 3) / 4; ++by) {
        for (uint32_t bx = 0; bx < (uint64_t{w} + 3) / 4; ++bx, src += bpb) {
            // bcdec reads words directly. Neither guest blocks nor caller destinations need be aligned.
            alignas(16) std::array<uint8_t, 16> block{};
            std::memcpy(block.data(), src, bpb);
            alignas(16) uint8_t rgba[64]{};
            float values[64]{}, channels[48]{};
            switch (format) {
                case VK_FORMAT_BC1_RGB_UNORM_BLOCK: case VK_FORMAT_BC1_RGB_SRGB_BLOCK:
                case VK_FORMAT_BC1_RGBA_UNORM_BLOCK: case VK_FORMAT_BC1_RGBA_SRGB_BLOCK:
                    bcdec_bc1(block.data(), rgba, 16);
                    if (format <= VK_FORMAT_BC1_RGB_SRGB_BLOCK)
                        for (int i = 0; i < 16; ++i) rgba[i * 4 + 3] = 255;
                    break;
                case VK_FORMAT_BC2_UNORM_BLOCK: case VK_FORMAT_BC2_SRGB_BLOCK: bcdec_bc2(block.data(), rgba, 16); break;
                case VK_FORMAT_BC3_UNORM_BLOCK: case VK_FORMAT_BC3_SRGB_BLOCK: bcdec_bc3(block.data(), rgba, 16); break;
                case VK_FORMAT_BC7_UNORM_BLOCK: case VK_FORMAT_BC7_SRGB_BLOCK: bcdec_bc7(block.data(), rgba, 16); break;
                default: {
                    int count = 0;
                    if (format == VK_FORMAT_BC4_UNORM_BLOCK || format == VK_FORMAT_BC4_SNORM_BLOCK) {
                        count = 1;
                        bcdec_bc4_float(block.data(), channels, 4, format == VK_FORMAT_BC4_SNORM_BLOCK);
                    } else if (format == VK_FORMAT_BC5_UNORM_BLOCK || format == VK_FORMAT_BC5_SNORM_BLOCK) {
                        count = 2;
                        bcdec_bc5_float(block.data(), channels, 8, format == VK_FORMAT_BC5_SNORM_BLOCK);
                    } else {
                        count = 3;
                        bcdec_bc6h_float(block.data(), channels, 12, format == VK_FORMAT_BC6H_SFLOAT_BLOCK);
                    }
                    for (int i = 0; i < 16; ++i) {
                        for (int c = 0; c < count; ++c) values[i * 4 + c] = channels[i * count + c];
                        values[i * 4 + 3] = 1.0f;
                    }
                    break;
                }
            }
            const auto* pixels = wide ? reinterpret_cast<const uint8_t*>(values) : rgba;
            for (uint32_t y = 0; y < std::min(4u, h - by * 4); ++y)
                std::memcpy(dst + (uint64_t{by * 4 + y} * w + bx * 4) * bpp, pixels + y * 4 * bpp,
                            std::min(4u, w - bx * 4) * bpp);
        }
    }
    return true;
}
}
