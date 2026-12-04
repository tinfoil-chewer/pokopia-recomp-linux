// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include "nxrt/gfx.h"
#include <span>

namespace nxrt::gfx {

// Capability/mode preflight, not a replacement for full SPIR-V validation.
// Attachment ordering must never satisfy a native image/SSBO interlock request.
bool validate_spirv_interlock(std::span<const uint32_t> words, const DeviceFeatures& features, std::string& error,
                             bool* device_refusal = nullptr);

// Admits an already-lowered, single-sample, single-color input-attachment shader.
// Only set 0/binding 0/input index 0 is admitted; no UBOs, SSBOs, other images,
// built-ins or native interlocks. Caller must bind that exact attachment view and
// use these exact shader words/subpass/blend states in the resulting pipeline.
// Does not translate NVN shaders or replace arbitrary interlock regions.
// On refusal both state objects are untouched.
bool configure_ordered_color_attachment(std::span<const uint32_t> fragment, const DeviceFeatures& features,
    VkSampleCountFlagBits samples, VkSubpassDescription& subpass,
    VkPipelineColorBlendStateCreateInfo& blend, std::string& error);

}  // namespace nxrt::gfx
