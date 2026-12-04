// SPDX-License-Identifier: GPL-3.0-or-later
// Owned 4x4 RGBA ramp: (85*x, 85*y, 42*(x+y), 255-51*y).
// Frozen astcenc 5.7.0 scalar -medium 4x4 encode/decode answers, separate LDR and sRGB profiles.
// These are ordinary endpoint/weight blocks, not void-extent constant-color blocks.
#pragma once
#include <array>
#include <cstdint>
namespace codec_fixture {
inline constexpr std::array<uint8_t, 16> astc_linear_block = {66,136,131,103,6,62,242,173,27,222,252,13,255,85,170,0,};
inline constexpr std::array<uint8_t, 64> astc_linear_pixels = {51,0,17,255,51,0,17,255,221,0,102,255,221,0,102,255,51,84,61,205,51,84,61,205,221,84,147,205,221,84,147,205,51,171,108,152,51,171,108,152,221,171,194,152,221,171,194,152,51,255,153,102,51,255,153,102,221,255,238,102,221,255,238,102,};
inline constexpr std::array<uint8_t, 16> astc_srgb_block = {66,136,131,103,6,62,242,173,27,222,252,13,255,85,170,0,};
inline constexpr std::array<uint8_t, 64> astc_srgb_pixels = {51,0,17,255,51,0,17,255,221,0,102,255,221,0,102,255,51,84,62,205,51,84,62,205,221,84,147,205,221,84,147,205,51,171,108,152,51,171,108,152,221,171,193,152,221,171,193,152,51,255,153,102,51,255,153,102,221,255,238,102,221,255,238,102,};
}
