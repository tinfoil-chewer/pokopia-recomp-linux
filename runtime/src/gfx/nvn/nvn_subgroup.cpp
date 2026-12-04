// SPDX-License-Identifier: GPL-3.0-or-later
#include "nvn_subgroup.h"

namespace nxrt::nvn::be {
namespace {
bool refuse(std::string& error, const char* message) {
    error = message;
    return false;
}
}

bool parse_shader_subgroup_size(std::string_view text, uint32_t& width) {
    width = 0;
    constexpr std::string_view whitespace = " \t\r\n";
    const auto first = text.find_first_not_of(whitespace);
    if (first == std::string_view::npos) return false;
    text = text.substr(first, text.find_last_not_of(whitespace) - first + 1);
    if (text == "32") width = 32;
    else if (text == "64") width = 64;
    return width != 0;
}

uint32_t required_shader_subgroup_size(const gfx::DeviceLimitsExt& limits, uint32_t width,
                                      VkShaderStageFlagBits stage) {
    if ((width != 32 && width != 64) || !limits.subgroup_size_control ||
        !(limits.required_subgroup_stages & stage) ||
        width < limits.min_subgroup_size || width > limits.max_subgroup_size) return 0;
    return width;
}

bool validate_shader_subgroups(std::span<const uint32_t> words, const gfx::DeviceLimitsExt& limits,
                              uint32_t width, bool strict, std::string& error, bool* device_refusal) {
    error.clear();
    if (device_refusal) *device_refusal = false;
    if (!strict) return true;  // Preserve the unspecialized PC renderer's existing policy.
    if (words.size() < 5 || words[0] != 0x07230203u)
        return refuse(error, "invalid SPIR-V header for subgroup admission");
    uint32_t operations = 0;
    VkShaderStageFlagBits stage{};
    unsigned entries = 0;
    bool dependent = false, unsupported = false;
    constexpr VkSubgroupFeatureFlags capabilities[] = {
        VK_SUBGROUP_FEATURE_BASIC_BIT, VK_SUBGROUP_FEATURE_VOTE_BIT,
        VK_SUBGROUP_FEATURE_ARITHMETIC_BIT, VK_SUBGROUP_FEATURE_BALLOT_BIT,
        VK_SUBGROUP_FEATURE_SHUFFLE_BIT, VK_SUBGROUP_FEATURE_SHUFFLE_RELATIVE_BIT,
        VK_SUBGROUP_FEATURE_CLUSTERED_BIT, VK_SUBGROUP_FEATURE_QUAD_BIT};
    constexpr VkShaderStageFlagBits stages[] = {
        VK_SHADER_STAGE_VERTEX_BIT, VK_SHADER_STAGE_TESSELLATION_CONTROL_BIT,
        VK_SHADER_STAGE_TESSELLATION_EVALUATION_BIT, VK_SHADER_STAGE_GEOMETRY_BIT,
        VK_SHADER_STAGE_FRAGMENT_BIT, VK_SHADER_STAGE_COMPUTE_BIT};
    for (size_t at = 5; at < words.size();) {
        const uint32_t count = words[at] >> 16, op = words[at] & 0xffffu;
        if (!count || count > words.size() - at)
            return refuse(error, "truncated SPIR-V instruction for subgroup admission");
        const auto ins = words.subspan(at, count);
        if (op == 17) {  // OpCapability
            if (count != 2) return refuse(error, "invalid subgroup capability instruction");
            if (ins[1] >= 61 && ins[1] <= 68) {
                operations |= capabilities[ins[1] - 61] | VK_SUBGROUP_FEATURE_BASIC_BIT;
            } else if (ins[1] == 4423 || ins[1] == 4431 || ins[1] == 5297) {
                dependent = unsupported = true;  // Legacy/partitioned subgroup extensions need a separate policy.
            }
        } else if (op >= 333 && op <= 366) {  // Core OpGroupNonUniform*
            dependent = true;
            operations |= VK_SUBGROUP_FEATURE_BASIC_BIT;
            if (op >= 334 && op <= 336) operations |= VK_SUBGROUP_FEATURE_VOTE_BIT;
            else if (op >= 337 && op <= 344) operations |= VK_SUBGROUP_FEATURE_BALLOT_BIT;
            else if (op >= 345 && op <= 346) operations |= VK_SUBGROUP_FEATURE_SHUFFLE_BIT;
            else if (op >= 347 && op <= 348) operations |= VK_SUBGROUP_FEATURE_SHUFFLE_RELATIVE_BIT;
            else if (op >= 349 && op <= 364) operations |= VK_SUBGROUP_FEATURE_ARITHMETIC_BIT;
            else if (op >= 365) operations |= VK_SUBGROUP_FEATURE_QUAD_BIT;
        } else if (op == 15) {  // OpEntryPoint
            if (count < 4) return refuse(error, "invalid subgroup entry point");
            ++entries;
            if (ins[1] < std::size(stages)) stage = stages[ins[1]];
        } else if (op == 71 && count >= 4 && ins[2] == 11) {  // OpDecorate BuiltIn
            if ((ins[3] >= 36 && ins[3] <= 41) || (ins[3] >= 4416 && ins[3] <= 4420)) {
                dependent = true;
                operations |= VK_SUBGROUP_FEATURE_BASIC_BIT;
            }
        }
        at += count;
    }
    if (unsupported) return refuse(error, "unadmitted subgroup extension capability");
    if (dependent && width != 32 && width != 64)
        return refuse(error, "subgroup shader requires explicit cache subgroup_size.txt (32 or 64)");
    if (dependent && (entries != 1 || !stage))
        return refuse(error, "subgroup operations unavailable for this shader stage");
    if (operations & ~limits.subgroup_ops) {
        if (device_refusal) *device_refusal = true;
        return refuse(error, "shader subgroup operations unavailable on the device");
    }
    if (!dependent) return true;
    if (!(limits.subgroup_stages & stage)) {
        if (device_refusal) *device_refusal = true;
        return refuse(error, "subgroup operations unavailable for this shader stage");
    }
    if (limits.subgroup_size != width && !required_shader_subgroup_size(limits, width, stage)) {
        if (device_refusal) *device_refusal = true;
        return refuse(error, "translated subgroup width cannot be selected for this shader stage");
    }
    return true;
}
}
