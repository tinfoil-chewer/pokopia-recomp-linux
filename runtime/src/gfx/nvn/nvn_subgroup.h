// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include "nxrt/gfx.h"
#include <span>
#include <string_view>

namespace nxrt::nvn::be {
bool parse_shader_subgroup_size(std::string_view text, uint32_t& width);
uint32_t required_shader_subgroup_size(const gfx::DeviceLimitsExt& limits, uint32_t width,
                                      VkShaderStageFlagBits stage);
// Conservative preflight, not full SPIR-V validation or a translation proof.
bool validate_shader_subgroups(std::span<const uint32_t> words, const gfx::DeviceLimitsExt& limits,
                              uint32_t width, bool strict, std::string& error, bool* device_refusal = nullptr);
}
