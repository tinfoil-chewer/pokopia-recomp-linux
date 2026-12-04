// SPDX-License-Identifier: GPL-3.0-or-later
#include "nvn_app.h"
#include "nvn_core.h"
#include "nvn_gpu_internal.h"
#include "nvn_texdata.h"
#include "nvn_texture_layout.h"
#include "nxrt/memory_telemetry.h"
#include "fixtures/texture_blocks.h"
#include "fixtures/texture_astc_gradient.h"

#include <cmath>
#include <cstdlib>

namespace be = nxrt::nvn::be;
namespace gpu = be::gpu;
namespace {
PFN_vkGetPhysicalDeviceImageFormatProperties2 real_image_properties;
VKAPI_ATTR VkResult VKAPI_CALL reject_compressed(VkPhysicalDevice device,
        const VkPhysicalDeviceImageFormatInfo2* info, VkImageFormatProperties2* properties) {
    if (be::portable_texture_format(info->format) != VK_FORMAT_UNDEFINED) return VK_ERROR_FORMAT_NOT_SUPPORTED;
    return real_image_properties(device, info, properties);
}
const nxrt::nvn::FormatInfo* format_info(VkFormat format) {
    for (int i = 0; i < nxrt::nvn::format_count(); ++i) {
        const auto* f = nxrt::nvn::format_at(i);
        if (f->vk == format) return f;
    }
    return nullptr;
}
bool check_texture(nvnapp::App& app, const codec_fixture::Fixture& fixture, bool expect_decode, bool force_rejection) {
    const auto memory_before = nxrt::gfx::decoded_texture_memory_stats();
    const auto* f = format_info(fixture.format);
    if (!f) return false;
    constexpr uint32_t width = 5, height = 7;
    auto texture = app.make_texture_2d(f->nvn, width, height, 0, 3, false);
    if (!texture) return false;
    auto* host = be::host_of<be::Texture>(texture->obj.get());
    const auto layout = be::compute_texture_layout(host->b);
    std::vector<uint8_t> linear(layout.layout.linear_size);
    for (size_t i = 0; i < linear.size(); i += fixture.bytes)
        std::memcpy(linear.data() + i, fixture.block.data(), fixture.bytes);
    if (!tegra::tile(layout.desc, layout.layout, linear.data(), texture->memory())) return false;

    // Test the production untile/level-table/conversion path before the real upload.
    be::TexCaps caps;
    caps.astc = caps.bc = !expect_decode;
    caps.bc7_transcode = false;
    be::PreparedTexture prepared;
    if (!be::prepare_texture(*host, caps, prepared) || prepared.transcoded != expect_decode ||
        prepared.level.size() != 3 || prepared.format != (expect_decode ? be::portable_texture_format(f->vk) : f->vk))
        return false;
    nxrt::gfx::Buffer readback;
    const auto allocations_before = app.dev->memory_stats();
    if (app.dev->create_buffer(prepared.data.size(), VK_BUFFER_USAGE_TRANSFER_DST_BIT, nxrt::gfx::MemoryUse::Readback,
                               &readback, "owned texture fallback oracle") != VK_SUCCESS) return false;
    const auto allocations_live = app.dev->memory_stats();
    if (!allocations_live.available || allocations_live.allocations != allocations_before.allocations + 1 ||
        allocations_live.bytes < allocations_before.bytes + prepared.data.size()) return false;
    NVNtexture alias{};
    NVNtextureBuilder builder{};
    app.api.nvnTextureBuilderSetDevice(&builder, app.device.get());
    app.api.nvnTextureBuilderSetDefaults(&builder);
    app.api.nvnTextureBuilderSetTarget(&builder, NVN_TEXTURE_TARGET_2D);
    app.api.nvnTextureBuilderSetSize2D(&builder, width, height);
    app.api.nvnTextureBuilderSetFormat(&builder, static_cast<NVNformat>(f->nvn));
    app.api.nvnTextureBuilderSetLevels(&builder, 3);
    app.api.nvnTextureBuilderSetStorage(&builder, texture->pool->obj.get(), static_cast<ptrdiff_t>(texture->offset));
    if (!app.api.nvnTextureInitialize(&alias, &builder)) return false;
    auto* alias_host = be::host_of<be::Texture>(&alias);
    bool uploaded = false;
    const auto before = nxrt::nvn::backend_stats();
    const uint64_t serial = gpu::run_frame_sync([&](gpu::Frame& frame) {
        real_image_properties = vkGetPhysicalDeviceImageFormatProperties2;
        if (force_rejection) vkGetPhysicalDeviceImageFormatProperties2 = reject_compressed;
        gpu::tex_ensure_current(host, frame);
        vkGetPhysicalDeviceImageFormatProperties2 = real_image_properties;
        if (!gpu::tex_image(host) || gpu::tex_vk_format(host) != prepared.format ||
            gpu::tex_layout(host) != VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL) return;
        const auto single = nxrt::gfx::decoded_texture_memory_stats();
        if (gpu::tex_image(alias_host) != gpu::tex_image(host)) return;
        const auto shared = nxrt::gfx::decoded_texture_memory_stats();
        if (single.images != shared.images || single.output_bytes != shared.output_bytes ||
            single.source_bytes != shared.source_bytes) return;
        gpu::ViewRequest request;
        request.format = f->vk; // a guest view must resolve to the decoded image, not the dummy
        if (!gpu::tex_sampled_view(host, request)) return;
        gpu::tex_transition(host, frame, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
        std::vector<VkBufferImageCopy> regions;
        for (uint32_t mip = 0; mip < prepared.level.size(); ++mip) {
            const auto& level = prepared.level[mip];
            VkBufferImageCopy region{};
            region.bufferOffset = level.offset;
            region.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, mip, 0, 1};
            region.imageExtent = {level.width, level.height, 1};
            regions.push_back(region);
        }
        vkCmdCopyImageToBuffer(frame.cb, gpu::tex_image(host), VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                              readback.buffer, static_cast<uint32_t>(regions.size()), regions.data());
        gpu::tex_transition(host, frame, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
        uploaded = true;
    });
    app.dev->invalidate_buffer(readback);
    const auto after = nxrt::nvn::backend_stats();
    bool ok = serial && uploaded && after.texture_uploads == before.texture_uploads + 1 &&
              after.textures_failed == before.textures_failed &&
              std::memcmp(readback.mapped, prepared.data.data(), prepared.data.size()) == 0;
    const auto memory_live = gpu::tex_stats().decoded_memory;
    ok &= memory_live.available && memory_live.images == memory_before.images + (expect_decode ? 1 : 0) &&
          memory_live.output_bytes == memory_before.output_bytes + (expect_decode ? prepared.data.size() : 0) &&
          memory_live.source_bytes == memory_before.source_bytes + (expect_decode ? linear.size() : 0) &&
          memory_live.cpu_working_bytes == 0;
    if (expect_decode)
        ok &= memory_live.cpu_output_cumulative >= memory_before.cpu_output_cumulative + 2 * prepared.data.size() &&
              memory_live.cpu_working_high_water >= prepared.data.size();
    nxrt::telemetry::MemorySampler sampler;
    std::puts(nxrt::telemetry::format_memory_snapshot(
        sampler.sample("owned-texture-live", app.dev.get(), memory_live, true)).c_str());
    if (expect_decode) {
        const bool wide = prepared.block_bytes == 16;
        const auto* pixels = static_cast<const uint8_t*>(readback.mapped);
        for (const auto& level : prepared.level)
            for (uint32_t y = 0; y < level.height; ++y) for (uint32_t x = 0; x < level.width; ++x) {
                const auto expected = codec_fixture::expected(fixture, x, y);
                for (int c = 0; c < 4; ++c) {
                    const size_t index = (y * level.width + x) * 4 + c;
                    float actual;
                    if (wide) std::memcpy(&actual, pixels + level.offset + index * 4, 4);
                    else actual = pixels[level.offset + index] / 255.0f;
                    ok &= std::abs(actual - expected[c]) < 0.00001f;
                }
            }
    }
    const auto before_buffer_free = app.dev->memory_stats();
    app.dev->destroy_buffer(readback);
    const auto after_buffer_free = app.dev->memory_stats();
    ok &= after_buffer_free.allocations + 1 == before_buffer_free.allocations &&
          after_buffer_free.bytes + prepared.data.size() <= before_buffer_free.bytes;
    if (ok && expect_decode && !fixture.pixels && fixture.format == VK_FORMAT_ASTC_4x4_UNORM_BLOCK) {
        auto command = app.make_cmdbuf();
        if (!command) return false;
        const auto buffer = app.make_buffer(256);
        std::memset(buffer.ptr, 0x5a, buffer.size);
        const auto stats = nxrt::nvn::backend_stats();
        const NVNcopyRegion region{0, 0, 0, width, height, 1};
        app.api.nvnCommandBufferBeginRecording(command->obj.get());
        app.api.nvnCommandBufferCopyBufferToTexture(command->obj.get(), buffer.address, texture->obj.get(), nullptr, &region, 0);
        app.api.nvnCommandBufferCopyTextureToBuffer(command->obj.get(), texture->obj.get(), nullptr, &region, buffer.address, 0);
        const auto handle = app.end_and_submit(*command);
        if (!handle) return false;
        app.finish();
        const auto rejected = nxrt::nvn::backend_stats();
        ok &= rejected.unsupported_ops == stats.unsupported_ops + 2 && rejected.copies == stats.copies &&
              std::all_of(buffer.ptr, buffer.ptr + buffer.size, [](uint8_t b) { return b == 0x5a; });
        app.api.nvnDeviceFinalizeCommandHandle(app.device.get(), handle);
        std::erase(app.command_handles, handle);
        if (ok) std::puts("PASS: raw compressed buffer transfers reject before interpreting blocks as decoded pixels");
    }
    app.api.nvnTextureFinalize(texture->obj.get());
    app.finish();
    const auto alias_alive = nxrt::gfx::decoded_texture_memory_stats();
    ok &= alias_alive.images == memory_live.images && alias_alive.output_bytes == memory_live.output_bytes;
    app.api.nvnTextureFinalize(&alias);
    app.finish();
    const auto memory_freed = nxrt::gfx::decoded_texture_memory_stats();
    ok &= memory_freed.available && memory_freed.images == memory_before.images &&
          memory_freed.output_bytes == memory_before.output_bytes && memory_freed.source_bytes == memory_before.source_bytes;
    std::printf("%s: %s %s -> Vulkan %d; production upload/readback, three mips, guest view\n",
                ok ? "PASS" : "FAIL", fixture.name, expect_decode ? "decoded" : "native", prepared.format);
    return ok;
}
}

int main(int argc, char** argv) {
    const bool force = argc == 2 && std::strcmp(argv[1], "--reject-compressed") == 0;
    if ((argc != 1 && !force) || !std::getenv("VK_DRIVER_FILES") || !std::getenv("NXRT_NVN_SHADER_CACHE")) {
        std::fputs("Select an explicit software VK_DRIVER_FILES and an isolated NXRT_NVN_SHADER_CACHE; optional --reject-compressed\n", stderr);
        return 1;
    }
    nvnapp::App app;
    nvnapp::App::Opts options;
    options.width = options.height = 16;
    if (!app.init(options)) return std::fprintf(stderr, "FAIL: %s\n", app.error.c_str()), 1;
    if (app.dev->properties().deviceType != VK_PHYSICAL_DEVICE_TYPE_CPU)
        return std::fputs("FAIL: codec oracle refuses non-software Vulkan\n", stderr), 1;
    std::printf("software codec oracle: %s; native ASTC=%u BC=%u; injected format rejection=%u\n",
                app.dev->properties().deviceName, app.dev->features().astc_ldr, app.dev->features().bc, force);
    int astc_support = 0;
    app.api.nvnDeviceGetInteger(app.device.get(), NVN_DEVICE_INFO_SUPPORTS_ASTC_FORMATS, &astc_support);
    if (!astc_support) return std::fputs("FAIL: initialized portable ASTC provider absent from guest support query\n", stderr), 1;
    // The rejection run starts with an empty format-query cache. The normal run queries every native format.
    for (int i = 0; !force && i < nxrt::nvn::format_count(); ++i) {
        const auto* f = nxrt::nvn::format_at(i);
        if (!f->bc && !f->astc) continue;
        nxrt::gfx::ImageDesc desc;
        desc.format = f->vk; desc.width = desc.height = 16;
        const bool native = app.dev->image_supported(desc);
        if ((!app.dev->features().astc_ldr && f->astc && native) || (!app.dev->features().bc && f->bc && native))
            return std::fputs("FAIL: format query fabricated native compressed support\n", stderr), 1;
        std::printf("format query: %s native=%u portable=%d\n", f->name, native, be::portable_texture_format(f->vk));
    }
    const std::array<uint8_t, 4> color{17, 85, 153, 221};
    for (auto format : {VK_FORMAT_ASTC_4x4_UNORM_BLOCK, VK_FORMAT_ASTC_12x12_SRGB_BLOCK}) {
        codec_fixture::Fixture fixture{"ASTC owned color", format, codec_fixture::astc_color(color), 16,
                                      {17.0f/255, 85.0f/255, 153.0f/255, 221.0f/255}};
        if (!check_texture(app, fixture, force || !app.dev->features().astc_ldr, force)) return 1;
    }
    for (auto format : {VK_FORMAT_ASTC_4x4_UNORM_BLOCK, VK_FORMAT_ASTC_4x4_SRGB_BLOCK}) {
        const bool srgb = format == VK_FORMAT_ASTC_4x4_SRGB_BLOCK;
        const codec_fixture::Fixture fixture{"ASTC owned gradient", format,
            srgb ? codec_fixture::astc_srgb_block : codec_fixture::astc_linear_block, 16, {},
            (srgb ? codec_fixture::astc_srgb_pixels : codec_fixture::astc_linear_pixels).data()};
        if (!check_texture(app, fixture, force || !app.dev->features().astc_ldr, force)) return 1;
    }
    // The rejection is scoped to an individual production image query. Real CPU Vulkan executes every decoded upload.
    for (const auto& fixture : codec_fixture::bcn())
        if (!check_texture(app, fixture, force || !app.dev->features().bc, force)) return 1;
    {
        const auto* f = format_info(VK_FORMAT_ASTC_4x4_UNORM_BLOCK);
        auto failed_texture = app.make_texture_2d(f->nvn, 5, 7, 0, 3, false);
        if (!failed_texture) return 1;
        auto* host = be::host_of<be::Texture>(failed_texture->obj.get());
        // The production device's extent preflight rejects before Vulkan allocation.
        host->b.width = app.dev->properties().limits.maxImageDimension2D + 1;
        const auto before = gpu::tex_stats();
        bool rejected = false;
        gpu::run_frame_sync([&](gpu::Frame&) { rejected = !gpu::tex_image(host); });
        const auto after = gpu::tex_stats();
        if (!rejected || after.failed != before.failed + 1 ||
            after.decoded_memory.images != before.decoded_memory.images ||
            after.decoded_memory.output_bytes != before.decoded_memory.output_bytes) return 1;
        app.api.nvnTextureFinalize(failed_texture->obj.get());
        app.finish();
        std::puts("PASS: failed production texture creation leaves decoded live accounting unchanged");
    }
    if (app.validation().errors || app.validation().warnings)
        return std::fputs("FAIL: texture oracle generated Vulkan validation messages\n", stderr), 1;
    // Keep an allocated decoded image alive through backend teardown.
    const auto* last_format = format_info(VK_FORMAT_ASTC_4x4_UNORM_BLOCK);
    auto last = app.make_texture_2d(last_format->nvn, 5, 7, 0, 3, false);
    if (!last) return 1;
    auto* last_host = be::host_of<be::Texture>(last->obj.get());
    bool last_created = false;
    gpu::run_frame_sync([&](gpu::Frame&) { last_created = gpu::tex_image(last_host) != VK_NULL_HANDLE; });
    if (!last_created) return 1;
    app.shutdown();
    const auto shutdown_memory = nxrt::gfx::decoded_texture_memory_stats();
    if (!shutdown_memory.available || shutdown_memory.images || shutdown_memory.output_bytes ||
        shutdown_memory.source_bytes || shutdown_memory.cpu_working_bytes) return 1;
    app.api.nvnTextureFinalize(last->obj.get());
    std::puts("PASS: live allocator, shared image, final-reference destruction and backend-shutdown accounting");
    std::puts("PASS: owned codec components only; game graphics boot/gameplay NOT established");
}
