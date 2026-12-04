// SPDX-License-Identifier: GPL-3.0-or-later
#include "nvn_device_caps.h"
#include "nxrt/gfx.h"

#include <algorithm>
#include <bit>
#include <limits>

namespace nxrt::nvn::be {
DeviceInfoCaps make_device_info_caps(const gfx::DeviceFeatures& f, const VkPhysicalDeviceLimits& l,
                                    const gfx::DeviceLimitsExt& x, bool stencil8, bool cpu_astc) {
    // Unknown hardware facts and operations not faithfully replayed remain unsupported.
    DeviceInfoCaps c{};
    auto limit = [&](NVNdeviceInfo query, uint64_t value, uint64_t engine_max) {
        c[static_cast<size_t>(query)] = static_cast<int>(std::min({value, engine_max, uint64_t{std::numeric_limits<int>::max()}}));
    };
    // Budget all five graphics stages; translated programs can additionally bind three internal uniform buffers.
    const uint32_t uniform_budget = std::min(l.maxPerStageDescriptorUniformBuffers, l.maxDescriptorSetUniformBuffers / 5);
    limit(NVN_DEVICE_INFO_UNIFORM_BUFFER_BINDINGS_PER_STAGE, uniform_budget > 3 ? uniform_budget - 3 : 0, 14);
    limit(NVN_DEVICE_INFO_MAX_UNIFORM_BUFFER_SIZE, l.maxUniformBufferRange, 65536);
    limit(NVN_DEVICE_INFO_COLOR_BUFFER_BINDINGS, l.maxColorAttachments, 8);
    limit(NVN_DEVICE_INFO_VERTEX_BUFFER_BINDINGS, l.maxVertexInputBindings, kVertexSlots);
    limit(NVN_DEVICE_INFO_VERTEX_ATTRIBUTES, l.maxVertexInputAttributes, kVertexSlots);
    limit(NVN_DEVICE_INFO_TRANSFORM_FEEDBACK_BUFFER_BINDINGS, f.transform_feedback ? x.max_transform_feedback_buffers : 0, 4);
    limit(NVN_DEVICE_INFO_SHADER_STORAGE_BUFFER_BINDINGS_PER_STAGE,
          std::min(l.maxPerStageDescriptorStorageBuffers, l.maxDescriptorSetStorageBuffers / 5), 16);
    limit(NVN_DEVICE_INFO_TEXTURE_BINDINGS_PER_STAGE,
          std::min({l.maxPerStageDescriptorSampledImages, l.maxPerStageDescriptorSamplers,
                    l.maxDescriptorSetSampledImages / 5, l.maxDescriptorSetSamplers / 5}), 32);
    limit(NVN_DEVICE_INFO_IMAGE_BINDINGS_PER_STAGE,
          std::min(l.maxPerStageDescriptorStorageImages, l.maxDescriptorSetStorageImages / 5), 8);
    limit(NVN_DEVICE_INFO_MAX_TEXTURE_ANISOTROPY, f.sampler_anisotropy ? static_cast<uint32_t>(std::clamp(l.maxSamplerAnisotropy, 1.0f, 16.0f)) : 1, 16);
    limit(NVN_DEVICE_INFO_MAX_COMPUTE_WORK_GROUP_SIZE_X, l.maxComputeWorkGroupSize[0], std::numeric_limits<int>::max());
    limit(NVN_DEVICE_INFO_MAX_COMPUTE_WORK_GROUP_SIZE_Y, l.maxComputeWorkGroupSize[1], std::numeric_limits<int>::max());
    limit(NVN_DEVICE_INFO_MAX_COMPUTE_WORK_GROUP_SIZE_Z, l.maxComputeWorkGroupSize[2], std::numeric_limits<int>::max());
    limit(NVN_DEVICE_INFO_MAX_COMPUTE_WORK_GROUP_SIZE_THREADS, l.maxComputeWorkGroupInvocations, std::numeric_limits<int>::max());
    limit(NVN_DEVICE_INFO_MAX_COMPUTE_DISPATCH_WORK_GROUPS_X, l.maxComputeWorkGroupCount[0], std::numeric_limits<int>::max());
    limit(NVN_DEVICE_INFO_MAX_COMPUTE_DISPATCH_WORK_GROUPS_Y, l.maxComputeWorkGroupCount[1], std::numeric_limits<int>::max());
    limit(NVN_DEVICE_INFO_MAX_COMPUTE_DISPATCH_WORK_GROUPS_Z, l.maxComputeWorkGroupCount[2], std::numeric_limits<int>::max());
    limit(NVN_DEVICE_INFO_MAX_VIEWPORTS, f.multi_viewport ? l.maxViewports : 1, 16);
    limit(NVN_DEVICE_INFO_MAX_TEXTURE_LEVELS, std::bit_width(l.maxImageDimension2D), 16);
    limit(NVN_DEVICE_INFO_MAX_TEXTURE_LAYERS, l.maxImageArrayLayers, 2048);
    limit(NVN_DEVICE_INFO_MAX_TEXTURE_SIZE, std::min(l.maxImageDimension1D, l.maxImageDimension2D), 16384);
    limit(NVN_DEVICE_INFO_MAX_BUFFER_TEXTURE_SIZE, l.maxTexelBufferElements, 134217728);
    limit(NVN_DEVICE_INFO_MAX_3D_TEXTURE_SIZE, l.maxImageDimension3D, 2048);
    limit(NVN_DEVICE_INFO_MAX_CUBE_MAP_TEXTURE_SIZE, l.maxImageDimensionCube, 16384);
    limit(NVN_DEVICE_INFO_MAX_RECTANGLE_TEXTURE_SIZE, l.maxImageDimension2D, 16384);
    limit(NVN_DEVICE_INFO_SUBPIXEL_BITS, l.subPixelPrecisionBits, 8);
    limit(NVN_DEVICE_INFO_MAX_PATCH_SIZE, f.tessellation_shader ? l.maxTessellationPatchSize : 0, 32);
    c[NVN_DEVICE_INFO_SUPPORTS_STENCIL8_FORMAT] = stencil8;
    c[NVN_DEVICE_INFO_SUPPORTS_ASTC_FORMATS] = f.astc_ldr || cpu_astc;
    c[NVN_DEVICE_INFO_SUPPORTS_FRAGMENT_SHADER_INTERLOCK] = f.fragment_shader_interlock;
    // The host chooses presentation mode; the NVN interval setter currently only stores guest metadata.
    return c;
}
}  // namespace nxrt::nvn::be
