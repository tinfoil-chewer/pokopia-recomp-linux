// SPDX-License-Identifier: GPL-3.0-or-later
#include "nvn_device_caps.h"
#include "nxrt/gfx.h"
#include "test_framework.h"

#include <climits>

NXTEST_GROUP(gfx_nvn_device_caps)
using namespace nxrt;
using namespace nxrt::nvn::be;

NXTEST(native_limits_budget_translation_resources_and_clamp_guest_maxima) {
    gfx::DeviceFeatures features{};
    VkPhysicalDeviceLimits limits{};
    limits.maxPerStageDescriptorUniformBuffers = 12;
    limits.maxDescriptorSetUniformBuffers = 72;
    limits.maxPerStageDescriptorStorageBuffers = 8;
    limits.maxDescriptorSetStorageBuffers = 20;
    limits.maxPerStageDescriptorSampledImages = 128;
    limits.maxPerStageDescriptorSamplers = 16;
    limits.maxDescriptorSetSampledImages = limits.maxDescriptorSetSamplers = 128;
    limits.maxUniformBufferRange = 16384;
    limits.maxImageDimension1D = limits.maxImageDimension2D = 8192;
    limits.maxVertexInputBindings = limits.maxVertexInputAttributes = 32;
    limits.maxComputeWorkGroupCount[0] = UINT32_MAX;
    limits.maxComputeWorkGroupSize[0] = 2048;
    const auto caps = make_device_info_caps(features, limits, {}, false, false);
    CHECK(caps[NVN_DEVICE_INFO_UNIFORM_BUFFER_BINDINGS_PER_STAGE] == 9);
    CHECK(caps[NVN_DEVICE_INFO_SHADER_STORAGE_BUFFER_BINDINGS_PER_STAGE] == 4);
    CHECK(caps[NVN_DEVICE_INFO_TEXTURE_BINDINGS_PER_STAGE] == 16);
    CHECK(caps[NVN_DEVICE_INFO_MAX_UNIFORM_BUFFER_SIZE] == 16384);
    CHECK(caps[NVN_DEVICE_INFO_MAX_TEXTURE_SIZE] == 8192);
    CHECK(caps[NVN_DEVICE_INFO_MAX_TEXTURE_LEVELS] == 14);
    CHECK(device_info_with_caps(NVN_DEVICE_INFO_VERTEX_ATTRIBUTES, 32, caps) == 32);
    CHECK(device_info_with_caps(NVN_DEVICE_INFO_VERTEX_ATTRIBUTES, 16, caps) == 16);
    CHECK(device_info_with_caps(NVN_DEVICE_INFO_MAX_COMPUTE_WORK_GROUP_SIZE_X, 1024, caps) == 1024);
    CHECK(device_info_with_caps(NVN_DEVICE_INFO_MAX_COMPUTE_WORK_GROUP_SIZE_X, 1536, caps) == 1536);
    CHECK(device_info_with_caps(NVN_DEVICE_INFO_MAX_COMPUTE_DISPATCH_WORK_GROUPS_X, INT_MAX, caps) == INT_MAX);
    CHECK(device_info_with_caps(NVN_DEVICE_INFO_MAX_COMPUTE_DISPATCH_WORK_GROUPS_X, 65535, caps) == 65535);
    limits.maxVertexInputAttributes = 16;
    limits.maxVertexInputBindings = 8;
    const auto smaller = make_device_info_caps(features, limits, {}, false, false);
    CHECK(device_info_with_caps(NVN_DEVICE_INFO_VERTEX_ATTRIBUTES, 32, smaller) == 16);
    CHECK(device_info_with_caps(NVN_DEVICE_INFO_VERTEX_BUFFER_BINDINGS, 32, smaller) == 8);
}

NXTEST(enabled_features_and_verified_format_providers_only) {
    gfx::DeviceFeatures features{};
    gfx::DeviceLimitsExt extended{};
    VkPhysicalDeviceLimits limits{};
    limits.maxSamplerAnisotropy = 8.5f;
    limits.maxViewports = 16;
    limits.maxTessellationPatchSize = 32;
    extended.max_transform_feedback_buffers = 2;
    auto caps = make_device_info_caps(features, limits, extended, false, false);
    CHECK(caps[NVN_DEVICE_INFO_MAX_TEXTURE_ANISOTROPY] == 1);
    CHECK(caps[NVN_DEVICE_INFO_MAX_VIEWPORTS] == 1);
    CHECK(caps[NVN_DEVICE_INFO_MAX_PATCH_SIZE] == 0);
    CHECK(caps[NVN_DEVICE_INFO_TRANSFORM_FEEDBACK_BUFFER_BINDINGS] == 0);
    CHECK(caps[NVN_DEVICE_INFO_SUPPORTS_ASTC_FORMATS] == 0);
    features.raster_order_color_attachment_access = true;
    features.fragment_shader_sample_interlock = features.fragment_shader_shading_rate_interlock = true;
    caps = make_device_info_caps(features, limits, extended, false, false);
    CHECK(caps[NVN_DEVICE_INFO_SUPPORTS_FRAGMENT_SHADER_INTERLOCK] == 0);
    features.sampler_anisotropy = features.multi_viewport = features.tessellation_shader = true;
    features.transform_feedback = features.fragment_shader_interlock = true;
    caps = make_device_info_caps(features, limits, extended, true, true);
    CHECK(caps[NVN_DEVICE_INFO_MAX_TEXTURE_ANISOTROPY] == 8);
    CHECK(caps[NVN_DEVICE_INFO_MAX_VIEWPORTS] == 16);
    CHECK(caps[NVN_DEVICE_INFO_MAX_PATCH_SIZE] == 32);
    CHECK(caps[NVN_DEVICE_INFO_TRANSFORM_FEEDBACK_BUFFER_BINDINGS] == 2);
    CHECK(caps[NVN_DEVICE_INFO_SUPPORTS_FRAGMENT_SHADER_INTERLOCK] == 1);
    CHECK(caps[NVN_DEVICE_INFO_SUPPORTS_ASTC_FORMATS] == 1);
    CHECK(caps[NVN_DEVICE_INFO_SUPPORTS_STENCIL8_FORMAT] == 1);
    CHECK(caps[NVN_DEVICE_INFO_SUPPORTS_MIN_MAX_FILTERING] == 0);
    CHECK(caps[NVN_DEVICE_INFO_SUPPORTS_DRAW_TEXTURE] == 0);
    CHECK(caps[NVN_DEVICE_INFO_SUPPORTS_SPARSE_TILED_PACKAGED_TEXTURES] == 0);
    CHECK(caps[NVN_DEVICE_INFO_SUPPORTS_ZERO_FROM_UNMAPPED_VIRTUAL_POOL_PAGES] == 0);
    CHECK(caps[NVN_DEVICE_INFO_SUPPORTS_SAMPLE_LOCATIONS] == 0);
    CHECK(caps[NVN_DEVICE_INFO_MAX_PRESENT_INTERVAL] == 0);
}

NXTEST(no_backend_preserves_guest_abi_not_console_hardware_claims) {
    const DeviceInfoCaps absent{};
    CHECK(device_info_with_caps(NVN_DEVICE_INFO_API_MAJOR_VERSION, 231, absent) == 231);
    CHECK(device_info_with_caps(NVN_DEVICE_INFO_UNIFORM_BUFFER_ALIGNMENT, 256, absent) == 256);
    CHECK(device_info_with_caps(NVN_DEVICE_INFO_MEMORY_POOL_PAGE_SIZE, 65536, absent) == 65536);
    CHECK(device_info_with_caps(NVN_DEVICE_INFO_TEXTURE_DESCRIPTOR_SIZE, 32, absent) == 32);
    CHECK(device_info_with_caps(NVN_DEVICE_INFO_MAX_TEXTURE_POOL_SIZE, 1048576, absent) == 1048576);
    CHECK(device_info_with_caps(NVN_DEVICE_INFO_MAX_TEXTURE_SIZE, 16384, absent) == 0);
    CHECK(device_info_with_caps(NVN_DEVICE_INFO_MAX_TEXTURE_ANISOTROPY, 16, absent) == 0);
    CHECK(device_info_with_caps(-1, 123, absent) == 0);
    CHECK(device_info_with_caps(0x62, 123, absent) == 0);
}
