// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include "third_party/nvn/nvn.h"

struct VkPhysicalDeviceLimits;
namespace nxrt::gfx { struct DeviceFeatures; struct DeviceLimitsExt; }

namespace nxrt::nvn::be {
inline constexpr uint32_t kVertexSlots = 32;
using DeviceInfoCaps = std::array<int, 0x62>;

// Guest layout/encoding and software object limits, not Vulkan descriptor layouts or host pages.
inline bool virtual_device_info(int info) {
    switch (info) {
        case NVN_DEVICE_INFO_API_MAJOR_VERSION: case NVN_DEVICE_INFO_API_MINOR_VERSION:
        case NVN_DEVICE_INFO_UNIFORM_BUFFER_ALIGNMENT: // Unaligned host bindings are copied into an aligned upload allocation.
        case NVN_DEVICE_INFO_COUNTER_ALIGNMENT:
        case NVN_DEVICE_INFO_TRANSFORM_FEEDBACK_BUFFER_ALIGNMENT:
        case NVN_DEVICE_INFO_TRANSFORM_FEEDBACK_CONTROL_ALIGNMENT:
        case NVN_DEVICE_INFO_INDIRECT_DRAW_ALIGNMENT: case NVN_DEVICE_INFO_INDIRECT_DISPATCH_ALIGNMENT:
        case NVN_DEVICE_INFO_TEXTURE_DESCRIPTOR_SIZE: case NVN_DEVICE_INFO_SAMPLER_DESCRIPTOR_SIZE:
        case NVN_DEVICE_INFO_RESERVED_TEXTURE_DESCRIPTORS: case NVN_DEVICE_INFO_RESERVED_SAMPLER_DESCRIPTORS:
        case NVN_DEVICE_INFO_COMMAND_BUFFER_COMMAND_ALIGNMENT: case NVN_DEVICE_INFO_COMMAND_BUFFER_CONTROL_ALIGNMENT:
        case NVN_DEVICE_INFO_COMMAND_BUFFER_MIN_COMMAND_SIZE: case NVN_DEVICE_INFO_COMMAND_BUFFER_MIN_CONTROL_SIZE:
        case NVN_DEVICE_INFO_SHADER_SCRATCH_MEMORY_SCALE_FACTOR_MINIMUM:
        case NVN_DEVICE_INFO_SHADER_SCRATCH_MEMORY_SCALE_FACTOR_RECOMMENDED:
        case NVN_DEVICE_INFO_SHADER_SCRATCH_MEMORY_ALIGNMENT: case NVN_DEVICE_INFO_SHADER_SCRATCH_MEMORY_GRANULARITY:
        case NVN_DEVICE_INFO_SHADER_SCRATCH_MEMORY_COMPUTE_SCALE_FACTOR_MINIMUM:
        case NVN_DEVICE_INFO_MAX_TEXTURE_POOL_SIZE: case NVN_DEVICE_INFO_MAX_SAMPLER_POOL_SIZE:
        case NVN_DEVICE_INFO_MEMPOOL_TEXTURE_OBJECT_PAGE_ALIGNMENT:
        case NVN_DEVICE_INFO_GLSLC_MAX_SUPPORTED_GPU_CODE_MAJOR_VERSION:
        case NVN_DEVICE_INFO_GLSLC_MIN_SUPPORTED_GPU_CODE_MAJOR_VERSION:
        case NVN_DEVICE_INFO_GLSLC_MAX_SUPPORTED_GPU_CODE_MINOR_VERSION:
        case NVN_DEVICE_INFO_GLSLC_MIN_SUPPORTED_GPU_CODE_MINOR_VERSION:
        case NVN_DEVICE_INFO_ZCULL_SAVE_RESTORE_ALIGNMENT:
        case NVN_DEVICE_INFO_LINEAR_TEXTURE_STRIDE_ALIGNMENT: case NVN_DEVICE_INFO_LINEAR_RENDER_TARGET_STRIDE_ALIGNMENT:
        case NVN_DEVICE_INFO_MEMORY_POOL_PAGE_SIZE: case NVN_DEVICE_INFO_UNIFORM_BUFFER_UPDATE_ALIGNMENT:
        case NVN_DEVICE_INFO_SUPPORTS_IMAGES_USING_TEXTURE_HANDLES:
        case NVN_DEVICE_INFO_SHADER_CODE_MEMORY_POOL_PADDING_SIZE:
        case NVN_DEVICE_INFO_QUEUE_COMMAND_MEMORY_GRANULARITY: case NVN_DEVICE_INFO_QUEUE_COMMAND_MEMORY_MIN_SIZE:
        case NVN_DEVICE_INFO_QUEUE_COMMAND_MEMORY_DEFAULT_SIZE: case NVN_DEVICE_INFO_QUEUE_COMPUTE_MEMORY_GRANULARITY:
        case NVN_DEVICE_INFO_QUEUE_COMPUTE_MEMORY_MIN_SIZE: case NVN_DEVICE_INFO_QUEUE_COMPUTE_MEMORY_DEFAULT_SIZE:
        case NVN_DEVICE_INFO_QUEUE_COMMAND_MEMORY_MIN_FLUSH_THRESHOLD:
        case NVN_DEVICE_INFO_MAX_TEXTURES_PER_WINDOW: case NVN_DEVICE_INFO_MIN_TEXTURES_PER_WINDOW:
        case NVN_DEVICE_INFO_QUEUE_CONTROL_MEMORY_MIN_SIZE: case NVN_DEVICE_INFO_QUEUE_CONTROL_MEMORY_DEFAULT_SIZE:
        case NVN_DEVICE_INFO_QUEUE_CONTROL_MEMORY_GRANULARITY: case NVN_DEVICE_INFO_DEBUG_GROUPS_MAX_DOMAIN_ID:
        case NVN_DEVICE_INFO_EVENTS_SUPPORT_REDUCTION_OPERATIONS:
            return true;
        default: return false;
    }
}

inline int device_info_with_caps(int info, int virtual_value, const DeviceInfoCaps& caps) {
    if (info < 0 || info >= static_cast<int>(caps.size())) return 0;
    return virtual_device_info(info) ? virtual_value : std::min(virtual_value, caps[static_cast<size_t>(info)]);
}

DeviceInfoCaps make_device_info_caps(const gfx::DeviceFeatures& features, const VkPhysicalDeviceLimits& limits,
                                    const gfx::DeviceLimitsExt& extended, bool stencil8, bool cpu_astc);
}  // namespace nxrt::nvn::be
