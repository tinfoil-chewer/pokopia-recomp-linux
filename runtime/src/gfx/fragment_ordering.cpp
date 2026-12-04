// SPDX-License-Identifier: GPL-3.0-or-later
#include "nxrt/fragment_ordering.h"

#include <array>

namespace nxrt::gfx {
namespace {
bool refuse(std::string& error, const char* message) {
    error = message;
    return false;
}

template<class Visitor>
bool instructions(std::span<const uint32_t> words, std::string& error, Visitor visit) {
    if (words.size() < 5 || words[0] != 0x07230203u)
        return refuse(error, "invalid SPIR-V header");
    for (size_t at = 5; at < words.size();) {
        const uint32_t count = words[at] >> 16;
        if (!count || count > words.size() - at)
            return refuse(error, "truncated SPIR-V instruction");
        if (!visit(words[at] & 0xffffu, words.subspan(at, count))) return false;
        at += count;
    }
    return true;
}

int capability_scope(uint32_t value) {
    switch (value) {
    case 5378: return 0;  // FragmentShaderPixelInterlockEXT
    case 5363: return 1;  // FragmentShaderSampleInterlockEXT
    case 5372: return 2;  // FragmentShaderShadingRateInterlockEXT
    default: return -1;
    }
}
}  // namespace

bool validate_spirv_interlock(std::span<const uint32_t> words, const DeviceFeatures& features, std::string& error,
                             bool* device_refusal) {
    error.clear();
    if (device_refusal) *device_refusal = false;
    const std::array enabled{features.fragment_shader_interlock, features.fragment_shader_sample_interlock,
                             features.fragment_shader_shading_rate_interlock};
    constexpr std::array names{"pixel fragment interlock unavailable", "sample fragment interlock unavailable",
                               "shading-rate fragment interlock unavailable"};
    std::array<bool, 3> capabilities{}, modes{};
    bool region = false;
    int unavailable = -1;
    if (!instructions(words, error, [&](uint32_t op, std::span<const uint32_t> ins) {
        int scope = -1;
        if (op == 17) {  // OpCapability
            if (ins.size() != 2) return refuse(error, "invalid OpCapability");
            scope = capability_scope(ins[1]);
            if (scope >= 0) capabilities[scope] = true;
        } else if (op == 16 || op == 331) {  // OpExecutionMode / OpExecutionModeId
            if (ins.size() < 3) return refuse(error, "invalid execution mode");
            if (ins[2] >= 5366 && ins[2] <= 5371) {
                if (op != 16 || ins.size() != 3) return refuse(error, "invalid interlock execution mode");
                scope = static_cast<int>((ins[2] - 5366) / 2);
                modes[scope] = true;
            }
        } else if (op == 5364 || op == 5365) {
            if (ins.size() != 1) return refuse(error, "invalid interlock instruction");
            region = true;
        } else if (op == 22 && ins.size() < 3) {
            return refuse(error, "invalid OpTypeFloat");
        }
        if (scope >= 0 && !enabled[scope] && unavailable < 0) unavailable = scope;
        return true;
    })) return false;
    bool has_mode = false;
    for (size_t i = 0; i < modes.size(); ++i) {
        if (modes[i] && !capabilities[i]) return refuse(error, "interlock execution mode lacks its capability");
        has_mode |= modes[i];
    }
    if (region && !has_mode) return refuse(error, "interlock region lacks an execution mode");
    if (unavailable >= 0) {
        if (device_refusal) *device_refusal = true;
        return refuse(error, names[unavailable]);
    }
    return true;
}

bool configure_ordered_color_attachment(std::span<const uint32_t> fragment, const DeviceFeatures& features,
    VkSampleCountFlagBits samples, VkSubpassDescription& subpass,
    VkPipelineColorBlendStateCreateInfo& blend, std::string& error) {
    error.clear();
    if (!features.raster_order_color_attachment_access)
        return refuse(error, "raster-order color attachment access unavailable");
    if (samples != VK_SAMPLE_COUNT_1_BIT)
        return refuse(error, "ordered color path admits single sampling only");
    if (!validate_spirv_interlock(fragment, DeviceFeatures{}, error)) return false;
    if (subpass.pipelineBindPoint != VK_PIPELINE_BIND_POINT_GRAPHICS ||
        subpass.inputAttachmentCount != 1 || subpass.colorAttachmentCount != 1 ||
        !subpass.pInputAttachments || !subpass.pColorAttachments || subpass.pDepthStencilAttachment ||
        subpass.pResolveAttachments || blend.attachmentCount != 1 || !blend.pAttachments ||
        blend.logicOpEnable || blend.pAttachments[0].blendEnable ||
        subpass.pInputAttachments[0].attachment == VK_ATTACHMENT_UNUSED ||
        subpass.pInputAttachments[0].attachment != subpass.pColorAttachments[0].attachment ||
        subpass.pInputAttachments[0].layout != VK_IMAGE_LAYOUT_GENERAL ||
        subpass.pColorAttachments[0].layout != VK_IMAGE_LAYOUT_GENERAL)
        return refuse(error, "ordered color path requires one unblended GENERAL input/color attachment");

    uint32_t descriptor = 0, index_target = 0, binding_target = 0, set_target = 0;
    uint32_t descriptors = 0, images = 0, entries = 0, image_type = 0, input_pointer = 0, input_pointers = 0;
    uint32_t descriptor_type = 0;
    if (!instructions(fragment, error, [&](uint32_t op, std::span<const uint32_t> ins) {
        auto need = [&](size_t count) { return ins.size() >= count || refuse(error, "short ordered-color instruction"); };
        if (op == 17) {
            if (!need(2)) return false;
            if (ins[1] != 1 && ins[1] != 40)
                return refuse(error, "ordered color shader capability outside Shader/InputAttachment");
        } else if (op == 14) {  // OpMemoryModel
            if (!need(3)) return false;
            if (ins[1] != 0) return refuse(error, "ordered color shader requires logical addressing");
        } else if (op == 15) {
            if (!need(4)) return false;
            if (ins[1] != 4) return refuse(error, "ordered color shader must be fragment-only");
            ++entries;
        } else if (op == 25) {  // OpTypeImage: SubpassData, not arrayed, not multisampled
            if (!need(9)) return false;
            if (ins[3] != 6 || ins[5] != 0 || ins[6] != 0)
                return refuse(error, "ordered color shader image is not a single-sample subpass input");
            image_type = ins[1];
            ++images;
        } else if (op == 32) {  // OpTypePointer
            if (!need(4)) return false;
            if (ins[2] == 0) {
                if (!image_type || ins[3] != image_type)
                    return refuse(error, "ordered color shader descriptor must directly name its subpass image");
                input_pointer = ins[1];
                ++input_pointers;
            }
        } else if (op == 26 || op == 27 || op == 99 || op == 5364 || op == 5365) {
            return refuse(error, "ordered color shader contains sampler/image store/native interlock");
        } else if (op == 59) {  // OpVariable storage class
            if (!need(4)) return false;
            switch (ins[3]) {
            case 0: descriptor = ins[2]; descriptor_type = ins[1]; ++descriptors; break;
            case 1: case 3: case 6: case 7: case 9: break;
            default: return refuse(error, "ordered color shader contains unsupported storage");
            }
        } else if (op == 71 || op == 72) {
            const size_t decoration = op == 71 ? 2 : 3;
            if (!need(decoration + 1)) return false;
            if (ins[decoration] == 11) return refuse(error, "ordered color shader contains a built-in");
            if (ins[decoration] == 33 || ins[decoration] == 34 || ins[decoration] == 43) {
                if (op != 71 || !need(4)) return refuse(error, "unsupported ordered color decoration");
                if (ins[3]) return refuse(error, "ordered color descriptor/index must be zero");
                if (ins[2] == 33) binding_target = ins[1];
                if (ins[2] == 34) set_target = ins[1];
                if (ins[2] == 43) index_target = ins[1];
            }
        } else if (op >= 73 && op <= 75) {
            return refuse(error, "ordered color shader decoration groups unsupported");
        }
        return true;
    })) return false;
    if (entries != 1 || images != 1 || descriptors != 1 || input_pointers != 1 || descriptor_type != input_pointer ||
        descriptor != index_target || descriptor != binding_target || descriptor != set_target)
        return refuse(error, "ordered color shader requires exactly one set-0/binding-0/index-0 input");
    subpass.flags |= VK_SUBPASS_DESCRIPTION_RASTERIZATION_ORDER_ATTACHMENT_COLOR_ACCESS_BIT_EXT;
    blend.flags |= VK_PIPELINE_COLOR_BLEND_STATE_CREATE_RASTERIZATION_ORDER_ATTACHMENT_ACCESS_BIT_EXT;
    return true;
}
}  // namespace nxrt::gfx
