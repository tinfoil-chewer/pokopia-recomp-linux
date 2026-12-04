// SPDX-License-Identifier: GPL-3.0-or-later
#include "guest_scene.h"
#include "nvn_app.h"
#include "nvn_core.h"

#include "vertex32.vert.h"
#include "magenta.frag.h"

#include <array>

namespace nxrt::android_gfx {
bool check_vertex32(nvnapp::App& app, std::string* error) {
    auto fail = [&](const char* reason) {
        if (error) *error = reason;
        NXLOG_E("android.vertex", "%s", reason);
        return false;
    };
    const auto& limits = app.dev->properties().limits;
    std::printf("vertex oracle: native attributes=%u bindings=%u; requires all 32\n",
                limits.maxVertexInputAttributes, limits.maxVertexInputBindings);
    if (limits.maxVertexInputAttributes < 32 || limits.maxVertexInputBindings < 32)
        return fail("selected software ICD cannot execute the 32-slot vertex oracle");
    std::printf("uniform oracle: native maxUniformBufferRange=%u; requires65536\n", limits.maxUniformBufferRange);
    if (limits.maxUniformBufferRange < 65536)
        return fail("selected software ICD cannot execute the full64KiB uniform/driver-constant shader path");
    struct Fixture {
        std::array<nvn::be::ShaderInfo, 2> shaders;
        std::string error;
        bool valid = false;
    };
    // ShaderInfo pointers may be retained by pipeline/prewarm caches until backend teardown.
    static const Fixture fixture = [] {
        Fixture f;
        f.shaders[0].spirv.assign(std::begin(vertex32_vert), std::end(vertex32_vert));
        f.shaders[1].spirv.assign(std::begin(magenta_frag), std::end(magenta_frag));
        for (size_t i = 0; i < f.shaders.size(); ++i) {
            auto& shader = f.shaders[i];
            shader.hash = i ? "0000000000000064" : "0000000000000032";
            if (!nvn::be::reflect_spirv(shader.spirv.data(), shader.spirv.size(), shader.refl, &f.error)) return f;
            shader.stage = shader.refl.stage;
        }
        f.valid = true;
        return f;
    }();
    if (!fixture.valid) return fail(fixture.error.c_str());
    const auto& bindings = fixture.shaders[1].refl.bindings;
    if (bindings.size() != 2 || bindings[0].nvn.source != nvn::be::NvnSource::DriverConstants ||
        bindings[1].nvn.source != nvn::be::NvnSource::UniformBlock || bindings[1].nvn.index != 0)
        return fail("owned uniform fixture did not reflect into the actual driver/uniform replay paths");
    auto& api = app.api;
    NVNprogram program{};
    if (!api.nvnProgramInitialize(&program, app.device.get())) return fail("synthetic program initialization failed");
    auto release = [&api](NVNprogram* p) { api.nvnProgramFinalize(p); };
    const std::unique_ptr<NVNprogram, decltype(release)> release_program(&program, release);
    // Inject only owned GLSL fixtures, not a fictional Maxwell translation or game shader cache.
    auto* host_program = nvn::be::host_of<nvn::be::Program>(&program);
    host_program->stage[0] = &fixture.shaders[0];
    host_program->stage[1] = &fixture.shaders[1];
    host_program->linked = true;
    const float positions[] = {-.5f, -.5f, 0, .5f, -.5f, 0, 0, .5f, 0};
    const auto vertices = app.make_buffer(sizeof positions, positions);
    std::vector<float> constants(65536 / sizeof(float), 0.0f);
    constants.front() = 0.25f;
    constants.back() = 0.75f;
    const auto uniform = app.make_buffer(65536, constants.data());
    std::array<nvnapp::App::Buf, 31> markers{};
    for (size_t i = 0; i < markers.size(); ++i) {
        const float marker[] = {static_cast<float>(i + 1), 0, 0};
        markers[i] = app.make_buffer(sizeof marker, marker);
    }
    std::array<NVNvertexAttribState, 32> attributes;
    std::array<NVNvertexStreamState, 32> streams;
    for (int i = 0; i < 32; ++i) {
        api.nvnVertexAttribStateSetDefaults(&attributes[i]);
        api.nvnVertexAttribStateSetFormat(&attributes[i], NVN_FORMAT_RGB32F, 0);
        api.nvnVertexAttribStateSetStreamIndex(&attributes[i], i);
        api.nvnVertexStreamStateSetDefaults(&streams[i]);
        api.nvnVertexStreamStateSetStride(&streams[i], i == 31 ? 12 : 0);
    }
    auto command = app.make_cmdbuf();
    if (!command) return fail("vertex oracle command-buffer initialization failed");
    auto* cb = command->obj.get();
    const int index = app.acquire();
    if (index < 0) return fail("vertex oracle acquisition failed");
    const auto& texture = app.window_textures[index];
    NVNtexture* targets[] = {texture->obj.get()};
    api.nvnCommandBufferBeginRecording(cb);
    api.nvnCommandBufferSetRenderTargets(cb, 1, targets, nullptr, nullptr, nullptr);
    api.nvnCommandBufferSetViewport(cb, 0, 0, texture->width, texture->height);
    api.nvnCommandBufferSetScissor(cb, 0, 0, texture->width, texture->height);
    const float black[4] = {0, 0, 0, 1};
    api.nvnCommandBufferClearColor(cb, 0, black, NVN_CLEAR_COLOR_MASK_RGBA);
    NVNblendState blend; api.nvnBlendStateSetDefaults(&blend);
    NVNcolorState color; api.nvnColorStateSetDefaults(&color);
    NVNchannelMaskState mask; api.nvnChannelMaskStateSetDefaults(&mask);
    NVNpolygonState polygon; api.nvnPolygonStateSetDefaults(&polygon);
    api.nvnPolygonStateSetCullFace(&polygon, NVN_FACE_NONE);
    NVNdepthStencilState depth; api.nvnDepthStencilStateSetDefaults(&depth);
    NVNmultisampleState samples; api.nvnMultisampleStateSetDefaults(&samples);
    api.nvnCommandBufferBindBlendState(cb, &blend);
    api.nvnCommandBufferBindColorState(cb, &color);
    api.nvnCommandBufferBindChannelMaskState(cb, &mask);
    api.nvnCommandBufferBindPolygonState(cb, &polygon);
    api.nvnCommandBufferBindDepthStencilState(cb, &depth);
    api.nvnCommandBufferBindMultisampleState(cb, &samples);
    api.nvnCommandBufferBindVertexAttribState(cb, 32, attributes.data());
    api.nvnCommandBufferBindVertexStreamState(cb, 32, streams.data());
    for (int i = 0; i < 32; ++i) {
        const auto& buffer = i == 31 ? vertices : markers[i];
        api.nvnCommandBufferBindVertexBuffer(cb, i, buffer.address, buffer.size);
    }
    api.nvnCommandBufferBindProgram(cb, &program, NVN_SHADER_STAGE_VERTEX_BIT | NVN_SHADER_STAGE_FRAGMENT_BIT);
    api.nvnCommandBufferBindUniformBuffer(cb, NVN_SHADER_STAGE_FRAGMENT, 0, uniform.address, uniform.size);
    api.nvnCommandBufferDrawArrays(cb, NVN_DRAW_PRIMITIVE_TRIANGLES, 0, 3);
    if (!app.end_and_submit(*command)) return fail("vertex oracle recording failed");
    std::vector<uint8_t> pixels;
    const bool captured = app.present_and_capture(index, &pixels);
    if (!captured || app.validation().errors) return fail("32-slot draw/capture reported a native or validation error");
    const auto extent = app.rend->extent();
    if (pixels.size() != static_cast<size_t>(extent.width) * extent.height * 4)
        return fail("32-slot capture has the wrong byte count");
    const size_t center = (static_cast<size_t>(extent.height / 2) * extent.width + extent.width / 2) * 4;
    const auto stats = nvn::backend_stats();
    std::printf("vertex oracle: draws=%llu skipped=%llu unsupported=%llu center=%u/%u/%u background=%u/%u/%u\n",
                static_cast<unsigned long long>(stats.draws), static_cast<unsigned long long>(stats.draws_skipped),
                static_cast<unsigned long long>(stats.unsupported_ops), pixels[center], pixels[center + 1], pixels[center + 2],
                pixels[0], pixels[1], pixels[2]);
    if (pixels[center] != 255 || pixels[center + 1] != 0 || pixels[center + 2] != 255 ||
        pixels[0] != 0 || pixels[1] != 0 || pixels[2] != 0)
        return fail("owned draw lost its32 vertex inputs, driver constants, full64KiB uniform data or background");
    std::puts("PASS: real NVN replay draws owned GLSL using all 32 vertex attributes/streams, including binding31");
    std::puts("PASS: real shader reads actual driver c0 and first/last words of a full64KiB bound uniform");
    return true;
}
}  // namespace nxrt::android_gfx
