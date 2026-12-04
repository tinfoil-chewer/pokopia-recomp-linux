// SPDX-License-Identifier: GPL-3.0-or-later
#include "nvn_app.h"
#include "nvn_core.h"
#include "ordering_nvn.vert.h"
#include "ordering_nvn_color.frag.h"
#include "ordering_nvn_bits.frag.h"

#include <array>
#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <string_view>

namespace {
constexpr uint32_t width = 32, height = 16;
std::array<nxrt::nvn::be::ShaderInfo, 3> shaders;
PFN_vkCmdBeginRendering real_dynamic = nullptr;
PFN_vkCmdBeginRenderPass real_classic = nullptr;
std::atomic<uint32_t> dynamic_passes{0}, classic_passes{0};

VKAPI_ATTR void VKAPI_CALL observe_dynamic(VkCommandBuffer command, const VkRenderingInfo* info) {
    if (info->colorAttachmentCount == 1 && info->pColorAttachments[0].imageLayout == VK_IMAGE_LAYOUT_GENERAL)
        ++dynamic_passes;
    real_dynamic(command, info);
}
VKAPI_ATTR void VKAPI_CALL observe_classic(VkCommandBuffer command, const VkRenderPassBeginInfo* info, VkSubpassContents contents) {
    ++classic_passes;
    real_classic(command, info, contents);
}
struct PassObservation {
    PassObservation() {
        dynamic_passes = classic_passes = 0;
        real_dynamic = vkCmdBeginRendering;
        real_classic = vkCmdBeginRenderPass;
        vkCmdBeginRendering = observe_dynamic;
        vkCmdBeginRenderPass = observe_classic;
    }
    ~PassObservation() {
        vkCmdBeginRendering = real_dynamic;
        vkCmdBeginRenderPass = real_classic;
    }
};

uint32_t answer(uint32_t order, uint32_t family) {
    uint32_t value = 0;
    for (uint32_t n = 0; n < 8; ++n) {
        const uint32_t k = (order >> (4 * n)) & 15;
        if (!family) value = (value ^ (0x9e3779b9u + k)) * (2 * k + 3) + k;
        else switch (k & 3) {
        case 0: value = (value << 3) | (value >> 29); break;
        case 1: value ^= 0x76543210u + k; break;
        case 2: value = value * (k + 1) + 17; break;
        case 3: value = (value & 0x0fffffffu) | (k << 28); break;
        }
    }
    return value;
}

bool run(nvnapp::App& app, std::string& error, bool enabled) {
    auto fail = [&](const char* reason) { error = reason; return false; };
    auto& api = app.api;
    auto target = app.make_texture_2d(NVN_FORMAT_R32UI, width, height, 0, 1, false);
    auto command = app.make_cmdbuf();
    const auto readback = app.make_buffer(width * height * 4);
    if (!target || !command || !readback.ptr) return fail("owned NVN allocation failed");
    NVNprogram program{};
    if (!api.nvnProgramInitialize(&program, app.device.get())) return fail("program initialization failed");
    auto finalize = [&](NVNprogram* p) { api.nvnProgramFinalize(p); };
    std::unique_ptr<NVNprogram, decltype(finalize)> program_owner(&program, finalize);
    auto* host = nxrt::nvn::be::host_of<nxrt::nvn::be::Program>(&program);
    host->stage[0] = &shaders[0];
    host->stage[1] = &shaders[1];
    host->linked = true;
    NVNvertexAttribState attribute;
    api.nvnVertexAttribStateSetDefaults(&attribute);
    api.nvnVertexAttribStateSetFormat(&attribute, NVN_FORMAT_R32F, 0);
    api.nvnVertexAttribStateSetStreamIndex(&attribute, 0);
    NVNvertexStreamState stream;
    api.nvnVertexStreamStateSetDefaults(&stream);
    api.nvnVertexStreamStateSetStride(&stream, 4);
    NVNcolorState color;
    api.nvnColorStateSetDefaults(&color);
    NVNblendState blend;
    api.nvnBlendStateSetDefaults(&blend);
    NVNchannelMaskState mask;
    api.nvnChannelMaskStateSetDefaults(&mask);
    NVNpolygonState polygon;
    api.nvnPolygonStateSetDefaults(&polygon);
    api.nvnPolygonStateSetCullFace(&polygon, NVN_FACE_NONE);
    NVNdepthStencilState depth;
    api.nvnDepthStencilStateSetDefaults(&depth);
    NVNmultisampleState samples;
    api.nvnMultisampleStateSetDefaults(&samples);
    uint32_t cases = 0;
    const auto before = nxrt::nvn::backend_stats();
    for (uint32_t packed : {0x76543210u, 0x01234567u, 0x31507426u, 0x62710453u}) {
        std::array<float, 24> keys;
        for (size_t i = 0; i < keys.size(); ++i) keys[i] = static_cast<float>((packed >> (4 * (i / 3))) & 15);
        const auto vertices = app.make_buffer(sizeof(keys), keys.data());
        for (uint32_t family : {0u, 1u})
            for (uint32_t primitives : {8u, 4u, 1u}) {
                host->stage[1] = &shaders[family + 1];
                auto* cb = command->obj.get();
                api.nvnCommandBufferBeginRecording(cb);
                NVNtexture* targets[]{target->obj.get()};
                api.nvnCommandBufferSetRenderTargets(cb, 1, targets, nullptr, nullptr, nullptr);
                api.nvnCommandBufferSetViewport(cb, 0, 0, width, height);
                api.nvnCommandBufferSetScissor(cb, 0, 0, width, height);
                if (cases) {
                    const uint32_t clear[4]{};
                    api.nvnCommandBufferClearColorui(cb, 0, clear, NVN_CLEAR_COLOR_MASK_RGBA);
                }
                api.nvnCommandBufferBindColorState(cb, &color);
                api.nvnCommandBufferBindBlendState(cb, &blend);
                api.nvnCommandBufferBindChannelMaskState(cb, &mask);
                api.nvnCommandBufferBindPolygonState(cb, &polygon);
                api.nvnCommandBufferBindDepthStencilState(cb, &depth);
                api.nvnCommandBufferBindMultisampleState(cb, &samples);
                api.nvnCommandBufferBindVertexAttribState(cb, 1, &attribute);
                api.nvnCommandBufferBindVertexStreamState(cb, 1, &stream);
                api.nvnCommandBufferBindVertexBuffer(cb, 0, vertices.address, vertices.size);
                api.nvnCommandBufferBindProgram(cb, &program, NVN_SHADER_STAGE_VERTEX_BIT | NVN_SHADER_STAGE_FRAGMENT_BIT);
                for (uint32_t first = 0; first < 8; first += primitives)
                    api.nvnCommandBufferDrawArrays(cb, NVN_DRAW_PRIMITIVE_TRIANGLES, first * 3, primitives * 3);
                if (enabled && app.dev->features().dynamic_rendering_local_read) {
                    const NVNcopyRegion region{0, 0, 0, width, height, 1};
                    api.nvnCommandBufferCopyTextureToBuffer(cb, target->obj.get(), nullptr, &region, readback.address, 0);
                }
                const auto handle = app.end_and_submit(*command);
                if (!handle) return fail("NVN command recording failed");
                app.finish();
                if (!enabled || !app.dev->features().dynamic_rendering_local_read) {
                    const auto refused = nxrt::nvn::backend_stats();
                    if (refused.draws != before.draws || refused.draws_skipped != before.draws_skipped + 1 ||
                        refused.unsupported_ops != before.unsupported_ops + (enabled ? 1 : 0))
                        return fail("disabled or unverified ordered NVN execution was not explicitly refused");
                    std::puts(enabled ? "PASS: missing dynamic local read explicitly refuses ordered NVN draw; no pixel claim" :
                                        "PASS: disabled ordered-color opt-in refuses owned NVN draw; no pixel claim");
                    return true;
                }
                const auto* pixels = reinterpret_cast<const uint32_t*>(readback.ptr);
                const auto wanted = answer(packed, family);
                for (uint32_t i = 0; i < width * height; ++i) {
                    if (pixels[i] == wanted) continue;
                    char text[240];
                    std::snprintf(text, sizeof(text), "NVN pixel %u: got %08x expected %08x order=%08x family=%u primitives=%u",
                                  i, pixels[i], wanted, packed, family, primitives);
                    return fail(text);
                }
                api.nvnDeviceFinalizeCommandHandle(app.device.get(), handle);
                std::erase(app.command_handles, handle);
                ++cases;
            }
    }
    const auto after = nxrt::nvn::backend_stats();
    if (after.draws != before.draws + 88 || after.draws_skipped != before.draws_skipped ||
        after.unsupported_ops != before.unsupported_ops)
        return fail("NVN ordered draws were lost, skipped or reported unsupported");
    // Both color slots alias deliberately: strict admission must refuse before Vulkan sees this shape.
    api.nvnCommandBufferBeginRecording(command->obj.get());
    NVNtexture* duplicated[]{target->obj.get(), target->obj.get()};
    api.nvnCommandBufferSetRenderTargets(command->obj.get(), 2, duplicated, nullptr, nullptr, nullptr);
    api.nvnCommandBufferDrawArrays(command->obj.get(), NVN_DRAW_PRIMITIVE_TRIANGLES, 0, 3);
    if (!app.end_and_submit(*command)) return fail("negative NVN command recording failed");
    app.finish();
    const auto refused = nxrt::nvn::backend_stats();
    if (refused.draws != after.draws || refused.draws_skipped != after.draws_skipped + 1 ||
        refused.unsupported_ops != after.unsupported_ops + 1)
        return fail("unsupported ordered attachment shape was not explicitly refused");
    api.nvnTextureFinalize(target->obj.get());
    app.finish();
    std::printf("PASS: %u exact NVN 32x16 uint RMW readbacks; fresh clear, ordinary/ordered transitions, 1/2/8 draws; invalid target refused\n", cases);
    return true;
}
}  // namespace

int main(int argc, char** argv) {
    const bool disabled = argc == 2 && std::string_view(argv[1]) == "--disabled";
    if (argc != 1 && !disabled) {
        std::fputs("usage: pokopia_ordered_nvn_probe [--disabled]\n", stderr);
        return 1;
    }
    if (setenv("NXRT_NVN_ORDERED_COLOR", disabled ? "0" : "1", 1) != 0) {
        std::perror("FAIL: explicitly enable owned ordered-color fixture");
        return 1;
    }
    if (!std::getenv("VK_DRIVER_FILES") || !std::getenv("NXRT_NVN_SHADER_CACHE") || !std::getenv("NXRT_NVN_CORPUS")) {
        std::fputs("FAIL: explicitly select software Vulkan and owned empty shader cache/corpus\n", stderr);
        return 1;
    }
    shaders[0].spirv.assign(std::begin(ordering_nvn_vert), std::end(ordering_nvn_vert));
    shaders[1].spirv.assign(std::begin(ordering_nvn_color_frag), std::end(ordering_nvn_color_frag));
    shaders[2].spirv.assign(std::begin(ordering_nvn_bits_frag), std::end(ordering_nvn_bits_frag));
    std::string error;
    for (size_t i = 0; i < shaders.size(); ++i) {
        auto& shader = shaders[i];
        shader.hash = i == 0 ? "0000000000000a10" : i == 1 ? "0000000000000a11" : "0000000000000a12";
        if (!nxrt::nvn::be::reflect_spirv(shader.spirv.data(), shader.spirv.size(), shader.refl, &error)) {
            std::fprintf(stderr, "FAIL: owned reflection: %s\n", error.c_str());
            return 1;
        }
        shader.stage = shader.refl.stage;
    }
    if (shaders[1].refl.bindings.size() != 1 ||
        shaders[1].refl.bindings[0].type != nxrt::nvn::be::DescriptorType::InputAttachment) {
        std::fputs("FAIL: owned subpass input did not reflect as an input attachment\n", stderr);
        return 1;
    }
    for (uint32_t generation = 1; generation <= 2; ++generation) {
        nvnapp::App app;
        nvnapp::App::Opts options;
        options.width = width;
        options.height = height;
        if (!app.init(options) || !app.dev->validation_enabled() ||
            app.dev->properties().deviceType != VK_PHYSICAL_DEVICE_TYPE_CPU) {
            std::fprintf(stderr, "FAIL: software validated NVN device: %s\n", app.error.c_str());
            return 1;
        }
        PassObservation observation;
        if (!run(app, error, !disabled)) {
            const auto stats = nxrt::nvn::backend_stats();
            const auto validation = app.validation();
            std::fprintf(stderr, "FAIL: %s (draws=%llu skipped=%llu unsupported=%llu dynamic=%u classic=%u validation=%llu/%llu %s)\n",
                error.c_str(), static_cast<unsigned long long>(stats.draws), static_cast<unsigned long long>(stats.draws_skipped),
                static_cast<unsigned long long>(stats.unsupported_ops), dynamic_passes.load(), classic_passes.load(),
                static_cast<unsigned long long>(validation.errors), static_cast<unsigned long long>(validation.warnings),
                validation.first_error.c_str());
            return 1;
        }
        const bool local = !disabled && app.dev->features().dynamic_rendering_local_read;
        if ((local && (!dynamic_passes || classic_passes)) || (!local && (classic_passes || dynamic_passes)) ||
            app.validation().errors || app.validation().warnings) {
            std::fprintf(stderr, "FAIL: wrong pass route or validation errors: dynamic=%u classic=%u errors=%llu warnings=%llu\n",
                dynamic_passes.load(), classic_passes.load(),
                static_cast<unsigned long long>(app.validation().errors), static_cast<unsigned long long>(app.validation().warnings));
            return 1;
        }
        std::printf("PASS: generation %u on %s: dynamic-local-read=%u classic=%u; zero validation warnings/errors\n",
                    generation, app.dev->properties().deviceName, dynamic_passes.load(), classic_passes.load());
        app.shutdown();
    }
}
