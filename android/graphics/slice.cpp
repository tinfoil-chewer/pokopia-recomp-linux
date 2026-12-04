// SPDX-License-Identifier: GPL-3.0-or-later
#include "slice.h"
#include "nxrt/ftrace.h"

#include <array>
#include <cmath>
#include <cstring>

#include "nvn_mask_clear.h"
#include "nvn_present_pass.h"
#include "nxrt/diag.h"
#include "nxrt/log.h"

namespace nxrt::android_gfx {
namespace {

struct OwnedImage {
    gfx::Device& device;
    gfx::Image image;
    ~OwnedImage() { device.destroy_image(image); }
};

struct WaitOnExit {
    gfx::Device& device;
    ~WaitOnExit() { device.wait_idle(); }
};

void image_barrier(VkCommandBuffer command, VkImage image, VkImageLayout old_layout, VkImageLayout new_layout) {
    const bool undefined = old_layout == VK_IMAGE_LAYOUT_UNDEFINED;
    VkImageMemoryBarrier2 barrier{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2};
    barrier.srcStageMask = undefined ? VK_PIPELINE_STAGE_2_NONE : VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT;
    barrier.srcAccessMask = undefined ? 0 : VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT;
    barrier.dstStageMask = undefined ? VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT : VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT;
    barrier.dstAccessMask = undefined ? VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT : VK_ACCESS_2_SHADER_SAMPLED_READ_BIT;
    barrier.oldLayout = old_layout;
    barrier.newLayout = new_layout;
    barrier.srcQueueFamilyIndex = barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    barrier.image = image;
    barrier.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    VkDependencyInfo dependency{VK_STRUCTURE_TYPE_DEPENDENCY_INFO};
    dependency.imageMemoryBarrierCount = 1;
    dependency.pImageMemoryBarriers = &barrier;
    vkCmdPipelineBarrier2(command, &dependency);
}
}  // namespace

bool check_nvn_presentation(gfx::Device& device, gfx::Renderer& renderer, std::string* error) {
    auto fail = [&](const std::string& message) {
        NXLOG_E("android.gfx", "%s", message.c_str());
        if (error) *error = message;
        return false;
    };
    const VkExtent2D extent = renderer.extent();
    if (!renderer.swapchain_ready() || extent.width < 2 || extent.height < 2)
        return fail("NVN presentation check requires an actual swapchain and drawable extent");
    OwnedImage source{device, {}};
    gfx::ImageDesc description;
    description.width = extent.width;
    description.height = extent.height;
    description.usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT;
    if (device.create_image(description, &source.image, error) != VK_SUCCESS) return false;
    nvn::be::MaskClear clear;
    nvn::be::PresentPass present;
    WaitOnExit wait{device};
    if (!clear.init(device) || !present.init(device, renderer.format()))
        return fail("production NVN clear/presentation shader initialization failed");

    const VkRect2D rectangle{{0, 0}, {extent.width / 2, extent.height / 2}};
    const std::array<float, 4> color{1.0f, 0.0f, 0.25f, 0.0f};
    std::array<uint32_t, 4> words;
    std::memcpy(words.data(), color.data(), sizeof(color));
    bool recorded = false;
    if (!device.submit_once([&](VkCommandBuffer command) {
        image_barrier(command, source.image.image, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL);
        VkRenderingAttachmentInfo attachment{VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO};
        attachment.imageView = source.image.view;
        attachment.imageLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
        attachment.loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
        attachment.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
        attachment.clearValue.color = {{0.25f, 0.5f, 0.75f, 1.0f}};
        VkRenderingInfo rendering{VK_STRUCTURE_TYPE_RENDERING_INFO};
        rendering.renderArea = {{0, 0}, extent};
        rendering.layerCount = 1;
        rendering.colorAttachmentCount = 1;
        rendering.pColorAttachments = &attachment;
        vkCmdBeginRendering(command, &rendering);
        recorded = clear.record(command, source.image.format, 1, 0, 0x5, 0, words.data(), rectangle, 1);
        vkCmdEndRendering(command);
        image_barrier(command, source.image.image, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
    }) || !recorded) return fail("production NVN masked-clear recording/submission failed");

    for (bool flip : {false, true}) {
        present.set_flip_y(flip);
        std::vector<uint8_t> pixels;
        uint32_t width = 0, height = 0;
        gfx::FrameInfo frame;
        if (!renderer.begin_frame(&frame)) return fail("could not acquire/begin a swapchain frame");
        if (frame.extent.width != extent.width || frame.extent.height != extent.height) {
            renderer.end_frame();
            return fail("surface resized during the fixed-size pixel check; retry on the replacement surface");
        }
        renderer.capture_next_frame(&pixels, &width, &height);
        present.record(frame.cmd, frame.view, frame.extent, source.image.view, extent, nullptr, false);
        renderer.end_frame();
        const auto frame_stats = renderer.stats();
        if (frame_stats.last_result != VK_SUCCESS && frame_stats.last_result != VK_SUBOPTIMAL_KHR)
            return fail("swapchain submission/presentation failed: " + std::to_string(frame_stats.last_result));
        if (pixels.size() != static_cast<size_t>(width) * height * 4 || width != extent.width || height != extent.height)
            return fail("swapchain readback unavailable or returned an unexpected extent");
        size_t wrong = 0;
        for (uint32_t y = 0; y < height; ++y) {
            for (uint32_t x = 0; x < width; ++x) {
                const bool changed = x < rectangle.extent.width &&
                    (flip ? y >= height - rectangle.extent.height : y < rectangle.extent.height);
                const std::array<int, 4> expected{changed ? 255 : 64, 128, changed ? 64 : 191, 255};
                const size_t offset = (static_cast<size_t>(y) * width + x) * 4;
                bool differs = false;
                for (size_t channel = 0; channel < 4; ++channel)
                    differs |= std::abs(static_cast<int>(pixels[offset + channel]) - expected[channel]) > 1;
                wrong += differs;
            }
        }
        if (wrong) return fail("NVN mask/scissor/presentation pixel mismatch: " + std::to_string(wrong));
        diag_frame_tick();
        ft::frame();
        NXLOG_I("android.gfx", "NVN_PRESENT_PASS %ux%u flip=%d pixels=%zu wrong=0", width, height, flip,
                pixels.size() / 4);
    }
    const auto stats = renderer.stats();
    if (stats.presents_succeeded < 2 || stats.swapchain_creates == 0)
        return fail("NVN pixels were not submitted through an actual swapchain presentation");
    return true;
}

}  // namespace nxrt::android_gfx
