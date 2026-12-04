// SPDX-License-Identifier: GPL-3.0-or-later
#include "nxrt/fragment_ordering.h"
#include "ordering.vert.h"
#include "ordering_color.frag.h"
#include "ordering_storage.frag.h"
#include "ordering_unordered.frag.h"

#include <array>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <vector>

namespace {
using namespace nxrt::gfx;
constexpr uint32_t width = 32, height = 16, bytes = width * height * 4;

uint32_t expected(uint32_t packed, uint32_t variant) {
    uint32_t value = 0;
    for (uint32_t i = 0; i < 8; ++i) {
        const uint32_t k = (packed >> (4 * i)) & 15u;
        if (!variant) value = (value ^ (0x9e3779b9u + k)) * (2 * k + 3) + k;
        else switch (k & 3) {
        case 0: value = (value << 3) | (value >> 29); break;
        case 1: value ^= 0x76543210u + k; break;
        case 2: value = value * (k + 1) + 17; break;
        case 3: value = (value & 0x0fffffffu) | (k << 28); break;
        }
    }
    return value;
}

bool check_preflight(Device& device, std::string& error) {
    for (uint32_t scope = 0; scope < 3; ++scope) {
        std::vector<uint32_t> code(std::begin(ordering_storage_frag), std::end(ordering_storage_frag));
        constexpr std::array<uint32_t, 3> caps{5378, 5363, 5372};
        for (size_t at = 5; at < code.size(); at += code[at] >> 16) {
            if ((code[at] & 0xffffu) == 17 && code[at + 1] == 5378) code[at + 1] = caps[scope];
            if ((code[at] & 0xffffu) == 16 && code[at + 2] == 5366) code[at + 2] = 5366 + 2 * scope;
        }
        for (uint32_t enabled_scope = 0; enabled_scope < 4; ++enabled_scope) {
            DeviceFeatures features;
            features.fragment_shader_interlock = enabled_scope == 0;
            features.fragment_shader_sample_interlock = enabled_scope == 1;
            features.fragment_shader_shading_rate_interlock = enabled_scope == 2;
            features.raster_order_color_attachment_access = true;
            if (validate_spirv_interlock(code, features, error) != (scope == enabled_scope)) {
                error = "interlock scopes were conflated or attachment access substituted for native interlock";
                return false;
            }
        }
    }
    DeviceFeatures no_interlock;
    no_interlock.raster_order_color_attachment_access = true;
    if (!validate_spirv_interlock(ordering_color_frag, no_interlock, error)) return false;
    auto malformed = std::vector<uint32_t>(std::begin(ordering_color_frag), std::end(ordering_color_frag));
    malformed.back() = 0xffff0000u;
    if (validate_spirv_interlock(malformed, device.features(), error)) return false;
    malformed.resize(4);
    if (validate_spirv_interlock(malformed, device.features(), error)) return false;

    VkAttachmentReference reference{0, VK_IMAGE_LAYOUT_GENERAL};
    VkSubpassDescription subpass{};
    subpass.pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS;
    subpass.inputAttachmentCount = subpass.colorAttachmentCount = 1;
    subpass.pInputAttachments = subpass.pColorAttachments = &reference;
    VkPipelineColorBlendAttachmentState attachment{};
    attachment.colorWriteMask = VK_COLOR_COMPONENT_R_BIT;
    VkPipelineColorBlendStateCreateInfo blend{VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO};
    blend.attachmentCount = 1;
    blend.pAttachments = &attachment;
    auto refused_unchanged = [&](std::span<const uint32_t> code, const DeviceFeatures& features,
                                VkSampleCountFlagBits samples) {
        return !configure_ordered_color_attachment(code, features, samples, subpass, blend, error) &&
               !subpass.flags && !blend.flags && !error.empty();
    };
    if (!refused_unchanged(ordering_color_frag, DeviceFeatures{}, VK_SAMPLE_COUNT_1_BIT) ||
        !refused_unchanged(ordering_color_frag, no_interlock, VK_SAMPLE_COUNT_2_BIT) ||
        !refused_unchanged(ordering_storage_frag, no_interlock, VK_SAMPLE_COUNT_1_BIT) ||
        !refused_unchanged(ordering_unordered_frag, no_interlock, VK_SAMPLE_COUNT_1_BIT) ||
        error != "ordered color shader contains unsupported storage")
        return false;
    reference.layout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
    if (!refused_unchanged(ordering_color_frag, no_interlock, VK_SAMPLE_COUNT_1_BIT)) return false;
    reference.layout = VK_IMAGE_LAYOUT_GENERAL;
    subpass.inputAttachmentCount = 0;
    if (!refused_unchanged(ordering_color_frag, no_interlock, VK_SAMPLE_COUNT_1_BIT)) return false;
    subpass.inputAttachmentCount = 1;
    return configure_ordered_color_attachment(ordering_color_frag, no_interlock, VK_SAMPLE_COUNT_1_BIT,
                                             subpass, blend, error);
}

struct Fixture {
    Device& gpu;
    std::string& error;
    bool native;
    Image color;
    Buffer readback;
    VkShaderModule vertex = VK_NULL_HANDLE, fragment = VK_NULL_HANDLE;
    VkDescriptorSetLayout descriptor_layout = VK_NULL_HANDLE;
    VkDescriptorPool pool = VK_NULL_HANDLE;
    VkDescriptorSet descriptor = VK_NULL_HANDLE;
    VkPipelineLayout layout = VK_NULL_HANDLE;
    VkRenderPass pass = VK_NULL_HANDLE;
    VkFramebuffer framebuffer = VK_NULL_HANDLE;
    VkPipeline pipeline = VK_NULL_HANDLE;
    bool initialized = false;

    ~Fixture() {
        const auto d = gpu.device();
        vkDestroyPipeline(d, pipeline, nullptr);
        vkDestroyFramebuffer(d, framebuffer, nullptr);
        vkDestroyRenderPass(d, pass, nullptr);
        vkDestroyPipelineLayout(d, layout, nullptr);
        vkDestroyDescriptorPool(d, pool, nullptr);
        vkDestroyDescriptorSetLayout(d, descriptor_layout, nullptr);
        vkDestroyShaderModule(d, fragment, nullptr);
        vkDestroyShaderModule(d, vertex, nullptr);
        gpu.destroy_buffer(readback);
        gpu.destroy_image(color);
    }
    bool ok(VkResult result, const char* operation) {
        if (result == VK_SUCCESS) return true;
        error = std::string(operation) + ": " + std::to_string(result);
        return false;
    }
    bool module(std::span<const uint32_t> code, VkShaderModule& out) {
        if (!validate_spirv_interlock(code, gpu.features(), error)) return false;
        VkShaderModuleCreateInfo info{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO};
        info.codeSize = code.size_bytes();
        info.pCode = code.data();
        return ok(vkCreateShaderModule(gpu.device(), &info, nullptr, &out), "create shader");
    }
    bool prepare() {
        const auto d = gpu.device();
        ImageDesc image;
        image.width = width;
        image.height = height;
        image.format = VK_FORMAT_R32_UINT;
        image.usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT |
                      VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_INPUT_ATTACHMENT_BIT;
        if (!ok(gpu.create_image(image, &color, &error), "create image") ||
            !ok(gpu.create_buffer(bytes, VK_BUFFER_USAGE_TRANSFER_DST_BIT | VK_BUFFER_USAGE_STORAGE_BUFFER_BIT,
                                  MemoryUse::Readback, &readback), "create readback") || !readback.mapped ||
            !module(ordering_vert, vertex) ||
            !module(native ? std::span<const uint32_t>(ordering_storage_frag) :
                             std::span<const uint32_t>(ordering_color_frag), fragment)) return false;

        const auto type = native ? VK_DESCRIPTOR_TYPE_STORAGE_BUFFER : VK_DESCRIPTOR_TYPE_INPUT_ATTACHMENT;
        VkDescriptorSetLayoutBinding binding{0, type, 1, VK_SHADER_STAGE_FRAGMENT_BIT, nullptr};
        VkDescriptorSetLayoutCreateInfo dl{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
        dl.bindingCount = 1;
        dl.pBindings = &binding;
        if (!ok(vkCreateDescriptorSetLayout(d, &dl, nullptr, &descriptor_layout), "descriptor layout")) return false;
        VkDescriptorPoolSize size{type, 1};
        VkDescriptorPoolCreateInfo dp{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
        dp.maxSets = dp.poolSizeCount = 1;
        dp.pPoolSizes = &size;
        if (!ok(vkCreateDescriptorPool(d, &dp, nullptr, &pool), "descriptor pool")) return false;
        VkDescriptorSetAllocateInfo alloc{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
        alloc.descriptorPool = pool;
        alloc.descriptorSetCount = 1;
        alloc.pSetLayouts = &descriptor_layout;
        if (!ok(vkAllocateDescriptorSets(d, &alloc, &descriptor), "descriptor set")) return false;
        VkDescriptorBufferInfo buffer_info{readback.buffer, 0, bytes};
        VkDescriptorImageInfo image_info{VK_NULL_HANDLE, color.view, VK_IMAGE_LAYOUT_GENERAL};
        VkWriteDescriptorSet write{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
        write.dstSet = descriptor;
        write.descriptorCount = 1;
        write.descriptorType = type;
        write.pBufferInfo = native ? &buffer_info : nullptr;
        write.pImageInfo = native ? nullptr : &image_info;
        vkUpdateDescriptorSets(d, 1, &write, 0, nullptr);
        VkPushConstantRange range{VK_SHADER_STAGE_FRAGMENT_BIT, 0, 8};
        VkPipelineLayoutCreateInfo pl{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
        pl.setLayoutCount = pl.pushConstantRangeCount = 1;
        pl.pSetLayouts = &descriptor_layout;
        pl.pPushConstantRanges = &range;
        if (!ok(vkCreatePipelineLayout(d, &pl, nullptr, &layout), "pipeline layout")) return false;

        VkAttachmentDescription attachment{};
        attachment.format = image.format;
        attachment.samples = VK_SAMPLE_COUNT_1_BIT;
        attachment.loadOp = VK_ATTACHMENT_LOAD_OP_LOAD;
        attachment.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
        attachment.stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
        attachment.stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
        attachment.initialLayout = attachment.finalLayout = VK_IMAGE_LAYOUT_GENERAL;
        VkAttachmentReference reference{0, VK_IMAGE_LAYOUT_GENERAL};
        VkSubpassDescription subpass{};
        subpass.pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS;
        subpass.colorAttachmentCount = 1;
        subpass.pColorAttachments = &reference;
        if (!native) {
            subpass.inputAttachmentCount = 1;
            subpass.pInputAttachments = &reference;
        }
        VkPipelineColorBlendAttachmentState blend_attachment{};
        blend_attachment.colorWriteMask = VK_COLOR_COMPONENT_R_BIT;
        VkPipelineColorBlendStateCreateInfo blend{VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO};
        blend.attachmentCount = 1;
        blend.pAttachments = &blend_attachment;
        if (!native && !configure_ordered_color_attachment(ordering_color_frag, gpu.features(),
                VK_SAMPLE_COUNT_1_BIT, subpass, blend, error)) return false;
        VkRenderPassCreateInfo rp{VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO};
        rp.attachmentCount = rp.subpassCount = 1;
        rp.pAttachments = &attachment;
        rp.pSubpasses = &subpass;
        if (!ok(vkCreateRenderPass(d, &rp, nullptr, &pass), "render pass")) return false;
        VkFramebufferCreateInfo fb{VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO};
        fb.renderPass = pass;
        fb.attachmentCount = fb.layers = 1;
        fb.pAttachments = &color.view;
        fb.width = width;
        fb.height = height;
        if (!ok(vkCreateFramebuffer(d, &fb, nullptr, &framebuffer), "framebuffer")) return false;

        VkPipelineShaderStageCreateInfo stages[2]{};
        for (auto& stage : stages) {
            stage.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
            stage.pName = "main";
        }
        stages[0].stage = VK_SHADER_STAGE_VERTEX_BIT;
        stages[0].module = vertex;
        stages[1].stage = VK_SHADER_STAGE_FRAGMENT_BIT;
        stages[1].module = fragment;
        VkPipelineVertexInputStateCreateInfo vi{VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO};
        VkPipelineInputAssemblyStateCreateInfo ia{VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO};
        ia.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
        VkViewport viewport{0, 0, float(width), float(height), 0, 1};
        VkRect2D scissor{{0, 0}, {width, height}};
        VkPipelineViewportStateCreateInfo vp{VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO};
        vp.viewportCount = vp.scissorCount = 1;
        vp.pViewports = &viewport;
        vp.pScissors = &scissor;
        VkPipelineRasterizationStateCreateInfo raster{VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO};
        raster.polygonMode = VK_POLYGON_MODE_FILL;
        raster.cullMode = VK_CULL_MODE_NONE;
        raster.lineWidth = 1;
        VkPipelineMultisampleStateCreateInfo ms{VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO};
        ms.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;
        VkGraphicsPipelineCreateInfo pipeline_info{VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO};
        pipeline_info.stageCount = 2;
        pipeline_info.pStages = stages;
        pipeline_info.pVertexInputState = &vi;
        pipeline_info.pInputAssemblyState = &ia;
        pipeline_info.pViewportState = &vp;
        pipeline_info.pRasterizationState = &raster;
        pipeline_info.pMultisampleState = &ms;
        pipeline_info.pColorBlendState = &blend;
        pipeline_info.layout = layout;
        pipeline_info.renderPass = pass;
        return ok(vkCreateGraphicsPipelines(d, VK_NULL_HANDLE, 1, &pipeline_info, nullptr, &pipeline), "pipeline");
    }

    bool run(uint32_t packed, uint32_t variant, uint32_t primitives_per_draw) {
        if (!gpu.submit_once([&](VkCommandBuffer cmd) {
            VkImageMemoryBarrier image{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
            image.srcAccessMask = initialized ? VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT : 0;
            image.dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
            image.oldLayout = initialized ? (native ? VK_IMAGE_LAYOUT_GENERAL : VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL) :
                                            VK_IMAGE_LAYOUT_UNDEFINED;
            image.newLayout = VK_IMAGE_LAYOUT_GENERAL;
            image.srcQueueFamilyIndex = image.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
            image.image = color.image;
            image.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
            vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0,
                                 0, nullptr, 0, nullptr, 1, &image);
            VkClearColorValue clear{};
            vkCmdClearColorImage(cmd, color.image, VK_IMAGE_LAYOUT_GENERAL, &clear, 1, &image.subresourceRange);
            image.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
            image.dstAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT | VK_ACCESS_INPUT_ATTACHMENT_READ_BIT;
            image.oldLayout = image.newLayout;
            vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT,
                VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT | VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, 0,
                0, nullptr, 0, nullptr, 1, &image);
            if (native) {
                VkMemoryBarrier memory{VK_STRUCTURE_TYPE_MEMORY_BARRIER};
                memory.srcAccessMask = VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT;
                memory.dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
                vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0,
                                     1, &memory, 0, nullptr, 0, nullptr);
                vkCmdFillBuffer(cmd, readback.buffer, 0, bytes, 0);
                memory.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
                memory.dstAccessMask = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT;
                vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, 0,
                                     1, &memory, 0, nullptr, 0, nullptr);
            }
            VkRenderPassBeginInfo begin{VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO};
            begin.renderPass = pass;
            begin.framebuffer = framebuffer;
            begin.renderArea = {{0, 0}, {width, height}};
            vkCmdBeginRenderPass(cmd, &begin, VK_SUBPASS_CONTENTS_INLINE);
            vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pipeline);
            vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, layout, 0, 1, &descriptor, 0, nullptr);
            const uint32_t constants[]{packed, variant};
            vkCmdPushConstants(cmd, layout, VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof(constants), constants);
            for (uint32_t first = 0; first < 8; first += primitives_per_draw)
                vkCmdDraw(cmd, primitives_per_draw * 3, 1, first * 3, 0);
            vkCmdEndRenderPass(cmd);
            if (!native) {
                image.srcAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
                image.dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
                image.newLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
                vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
                                     0, 0, nullptr, 0, nullptr, 1, &image);
                VkBufferImageCopy copy{};
                copy.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
                copy.imageExtent = {width, height, 1};
                vkCmdCopyImageToBuffer(cmd, color.image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, readback.buffer, 1, &copy);
            }
            VkMemoryBarrier host{VK_STRUCTURE_TYPE_MEMORY_BARRIER};
            host.srcAccessMask = native ? VK_ACCESS_SHADER_WRITE_BIT : VK_ACCESS_TRANSFER_WRITE_BIT;
            host.dstAccessMask = VK_ACCESS_HOST_READ_BIT;
            vkCmdPipelineBarrier(cmd, native ? VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT : VK_PIPELINE_STAGE_TRANSFER_BIT,
                                 VK_PIPELINE_STAGE_HOST_BIT, 0, 1, &host, 0, nullptr, 0, nullptr);
        })) {
            error = "ordering submission failed";
            return false;
        }
        initialized = true;
        gpu.invalidate_buffer(readback);
        const auto* pixels = static_cast<const uint32_t*>(readback.mapped);
        const uint32_t wanted = expected(packed, variant);
        for (uint32_t i = 0; i < width * height; ++i) {
            if (pixels[i] == wanted) continue;
            char message[240];
            std::snprintf(message, sizeof(message),
                "%s ordering pixel %u: got %08x expected %08x (sequence=%08x variant=%u primitives/draw=%u)",
                native ? "native" : "attachment", i, pixels[i], wanted, packed, variant, primitives_per_draw);
            error = message;
            return false;
        }
        return true;
    }
};
}  // namespace

int main() {
    if (!std::getenv("VK_DRIVER_FILES")) {
        std::fputs("FAIL: explicitly select an owned software Vulkan ICD\n", stderr);
        return 1;
    }
    std::string error;
    DeviceDesc desc;
    desc.headless = desc.validation = 1;
    auto device = Device::create(desc, &error);
    if (!device || !device->validation_enabled() || !check_preflight(*device, error)) {
        std::fprintf(stderr, "FAIL: ordering preflight/device: %s\n", error.c_str());
        return 1;
    }
    std::printf("device=%s pixel=%d sample=%d shading_rate=%d raster_order_color=%d\n",
        device->properties().deviceName, device->features().fragment_shader_interlock,
        device->features().fragment_shader_sample_interlock, device->features().fragment_shader_shading_rate_interlock,
        device->features().raster_order_color_attachment_access);
    for (uint32_t variant : {0u, 1u}) {
        if (expected(0x76543210u, variant) == expected(0x01234567u, variant)) {
            std::fputs("FAIL: fixture is not order-sensitive\n", stderr);
            return 1;
        }
    }
    for (bool native : {false, true}) {
        if (native && !device->features().fragment_shader_interlock) {
            if (validate_spirv_interlock(ordering_storage_frag, device->features(), error)) return 1;
            std::printf("REFUSED before module creation: native storage ordering: %s\n", error.c_str());
            continue;
        }
        Fixture fixture{*device, error, native};
        if (!fixture.prepare()) {
            std::fprintf(stderr, "FAIL: ordering preparation: %s\n", error.c_str());
            return 1;
        }
        uint32_t cases = 0;
        for (uint32_t packed : {0x76543210u, 0x01234567u, 0x31507426u, 0x62710453u})
            for (uint32_t variant : {0u, 1u})
                for (uint32_t primitives : {8u, 4u, 1u}) {
                    if (!fixture.run(packed, variant, primitives)) {
                        std::fprintf(stderr, "FAIL: %s\n", error.c_str());
                        return 1;
                    }
                    ++cases;
                }
        std::printf("PASS: %s: %u exact 32x16 uint readbacks, 8 overlapping primitives, 1/2/8 draws\n",
                    native ? "native pixel interlock/SSBO" : "raster-order input/color attachment", cases);
    }
    const auto validation = device->validation_stats();
    if (validation.errors || validation.warnings) {
        std::fprintf(stderr, "FAIL: validation errors=%llu warnings=%llu: %s\n",
            static_cast<unsigned long long>(validation.errors), static_cast<unsigned long long>(validation.warnings),
            validation.first_error.c_str());
        return 1;
    }
    std::puts("PASS: scope/resource/malformed/state refusal preflight; zero Vulkan validation warnings/errors");
    return 0;
}
