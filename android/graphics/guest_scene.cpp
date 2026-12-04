// SPDX-License-Identifier: GPL-3.0-or-later
#include "guest_scene.h"
#include "nvn_app.h"
#include "nxrt/game.h"

#include <array>
#include <cmath>
#include <cstring>

namespace nxrt::android_gfx {

bool check_guest_nvn(nvnapp::App& app, std::string* error) {
    auto fail = [&](const char* reason) {
        NXLOG_E("android.nvn", "%s", reason);
        if (error) *error = reason;
        return false;
    };
    auto command = app.make_cmdbuf();
    if (!command) return fail("NVN command-buffer initialization failed");
    auto* cb = command->obj.get();
    auto& api = app.api;
    auto query = [&](NVNdeviceInfo name) {
        int value = -1;
        api.nvnDeviceGetInteger(app.device.get(), name, &value);
        return value;
    };
    const auto* previous_game = game::current();
    game::Info synthetic_switch2{};
    synthetic_switch2.platform = game::Platform::Switch2;
    game::set_current(&synthetic_switch2);
    const auto& limits = app.dev->properties().limits;
    std::printf("format oracle: maintenance5 enabled=%u\n", app.dev->features().maintenance5 ? 1u : 0u);
    if (!app.dev->features().maintenance5) {
        for (const auto format : {VK_FORMAT_A1B5G5R5_UNORM_PACK16_KHR, VK_FORMAT_A8_UNORM_KHR}) {
            const auto before = app.dev->format_check_stats().checks;
            const auto properties = app.dev->format_properties(format);
            gfx::ImageDesc image;
            image.format = format;
            std::string why;
            if (properties.bufferFeatures || properties.linearTilingFeatures || properties.optimalTilingFeatures ||
                app.dev->image_supported(image, &why) || why.find("not enabled") == std::string::npos ||
                app.dev->format_check_stats().checks != before)
                return fail("unavailable maintenance5 format reached a native query or advertised support");
        }
    }
    const bool queries_ok = query(NVN_DEVICE_INFO_API_MAJOR_VERSION) == 231 &&
        query(NVN_DEVICE_INFO_UNIFORM_BUFFER_ALIGNMENT) == 256 &&
        query(NVN_DEVICE_INFO_VERTEX_ATTRIBUTES) == static_cast<int>(std::min(32u, limits.maxVertexInputAttributes)) &&
        query(NVN_DEVICE_INFO_MAX_COMPUTE_WORK_GROUP_SIZE_X) == static_cast<int>(std::min(1024u, limits.maxComputeWorkGroupSize[0])) &&
        query(NVN_DEVICE_INFO_MAX_TEXTURE_SIZE) == static_cast<int>(std::min({16384u, limits.maxImageDimension1D, limits.maxImageDimension2D})) &&
        query(NVN_DEVICE_INFO_SUPPORTS_MIN_MAX_FILTERING) == 0 && query(NVN_DEVICE_INFO_SUPPORTS_DRAW_TEXTURE) == 0 &&
        query(NVN_DEVICE_INFO_SUPPORTS_SAMPLE_LOCATIONS) == 0;
    game::set_current(previous_game);
    if (!queries_ok) return fail("NVN2 device queries exceed the enabled Vulkan/implemented replay capabilities");
    std::array<uint32_t, 16> pattern{};
    const auto source = app.make_buffer(sizeof(pattern));
    const auto destination = app.make_buffer(sizeof(pattern));
    const auto cleared = app.make_buffer(sizeof(pattern));
    for (uint32_t iteration = 1; iteration <= 2; ++iteration) {
        for (size_t word = 0; word < pattern.size(); ++word) pattern[word] = iteration * 0x11220000u + word;
        std::memcpy(source.ptr, pattern.data(), sizeof(pattern));
        std::memset(destination.ptr, 0, sizeof(pattern));
        std::memset(cleared.ptr, 0, sizeof(pattern));
        api.nvnCommandBufferBeginRecording(cb);
        api.nvnCommandBufferCopyBufferToBuffer(cb, source.address, destination.address, sizeof(pattern), 0);
        api.nvnCommandBufferClearBuffer(cb, cleared.address, sizeof(pattern), iteration);
        if (!app.end_and_submit(*command)) return fail("NVN buffer-command recording failed");
        app.finish();
        if (std::memcmp(destination.ptr, pattern.data(), sizeof(pattern)) != 0)
            return fail("NVN CPU-to-GPU-to-CPU buffer copy lost data or reused a stale shadow");
        for (size_t word = 0; word < pattern.size(); ++word) {
            uint32_t value;
            std::memcpy(&value, cleared.ptr + word * sizeof(value), sizeof(value));
            if (value != iteration) return fail("NVN GPU buffer clear did not write back to guest memory");
        }
    }
    const auto shared_page = app.make_buffer(128, nullptr, 4096);
    for (uint32_t iteration = 1; iteration <= 8; ++iteration) {
        std::memset(shared_page.ptr, 0, shared_page.size);
        api.nvnCommandBufferBeginRecording(cb);
        api.nvnCommandBufferClearBuffer(cb, shared_page.address, shared_page.size, iteration);
        if (!app.end_and_submit(*command)) return fail("NVN chained clear recording failed");
        api.nvnCommandBufferBeginRecording(cb);
        api.nvnCommandBufferClearBuffer(cb, shared_page.address, 16, iteration + 1);
        api.nvnCommandBufferCopyBufferToBuffer(cb, shared_page.address + 16, shared_page.address + 64, 48, 0);
        if (!app.end_and_submit(*command)) return fail("NVN chained copy recording failed");
        app.finish();
        for (size_t word = 0; word < shared_page.size / sizeof(uint32_t); ++word) {
            uint32_t value;
            std::memcpy(&value, shared_page.ptr + word * sizeof(value), sizeof(value));
            if (value != (word < 4 ? iteration + 1 : iteration))
                return fail("NVN same-page partial write destroyed an earlier GPU result");
        }
    }
    const size_t event_offset = app.pool_main->take(64, 64);
    NVNeventBuilder builder;
    api.nvnEventBuilderSetDefaults(&builder);
    api.nvnEventBuilderSetStorage(&builder, app.pool_main->obj.get(), static_cast<int64_t>(event_offset));
    NVNevent event{};
    if (!api.nvnEventInitialize(&event, &builder)) return fail("NVN event initialization failed");
    api.nvnEventSignal(&event, NVN_EVENT_SIGNAL_MODE_WRITE, UINT32_MAX);
    api.nvnEventSignal(&event, NVN_EVENT_SIGNAL_MODE_ADD, 2);
    const auto event_value = api.nvnEventGetValue(&event);
    api.nvnEventFinalize(&event);
    if (event_value != 1) return fail("NVN acquire/release event atomics lost 32-bit wraparound");
    NXLOG_I("android.nvn", "repeated_buffer_copy/clear_writeback/same_page_dependencies/event_atomics=PASS");
    return check_guest_present(app, *command, error);
}

bool check_guest_present(nvnapp::App& app, nvnapp::App::CmdBuf& command, std::string* error) {
    auto fail = [&](const char* reason) {
        NXLOG_E("android.nvn", "%s", reason);
        if (error) *error = reason;
        return false;
    };
    auto* cb = command.obj.get();
    auto& api = app.api;
    const int index = app.acquire();
    if (index < 0 || static_cast<size_t>(index) >= app.window_textures.size()) return fail("NVN texture acquisition failed");
    NVNtexture* targets[] = {app.window_textures[index]->obj.get()};
    api.nvnCommandBufferBeginRecording(cb);
    api.nvnCommandBufferSetRenderTargets(cb, 1, targets, nullptr, nullptr, nullptr);
    api.nvnCommandBufferSetViewport(cb, 0, 0, app.width, app.height);
    api.nvnCommandBufferSetScissor(cb, 0, 0, app.width, app.height);
    const float color[4] = {1, 0, 0.25f, 1};
    api.nvnCommandBufferClearColor(cb, 0, color, NVN_CLEAR_COLOR_MASK_RGBA);
    const auto handle = api.nvnCommandBufferEndRecording(cb);
    if (!handle) return fail("NVN command recording/submission failed");
    api.nvnQueueSubmitCommands(app.queue.get(), 1, &handle);
    std::vector<uint8_t> pixels;
    const auto extent = app.rend->extent();
    const bool captured = app.present_and_capture(index, &pixels);
    api.nvnDeviceFinalizeCommandHandle(app.device.get(), handle);
    if (!captured || pixels.size() != size_t{extent.width} * extent.height * 4) {
        const auto stats = app.rend->stats();
        std::fprintf(stderr, "capture: renderer=%ux%u guest=%dx%d bytes=%zu presents=%llu result=%d\n",
                     extent.width, extent.height, app.width, app.height, pixels.size(),
                     static_cast<unsigned long long>(stats.presents_succeeded), static_cast<int>(stats.last_result));
        return fail("NVN presentation did not yield complete readback");
    }
    for (size_t offset = 0; offset < pixels.size(); offset += 4)
        if (pixels[offset] != 255 || pixels[offset + 1] != 0 || std::abs(int{pixels[offset + 2]} - 64) > 1 || pixels[offset + 3] != 255)
            return fail("NVN command replay produced incorrect pixels");
    app.finish();
    const auto stats = nvn::backend_stats();
    const auto presentation = app.rend->stats();
    if (!stats.submits || !stats.clears || !stats.presents || !presentation.presents_succeeded ||
        !nvn::backend_can_present() || presentation.last_result != VK_SUCCESS)
        return fail("NVN counters do not establish an actual replayed and presented frame");
    if (nvn::abi::mismatches() || app.validation().errors) return fail("NVN ABI mismatch or Vulkan validation error");
    if (stats.unsupported_ops || stats.missing_handles || stats.unresolved_addresses)
        return fail("NVN replay encountered unsupported operations, missing handles or unresolved GPU addresses");
    NXLOG_I("android.nvn", "GUEST_NVN_CLEAR_PASS %ux%u pixels=%zu wrong=0 submits=%llu clears=%llu actual_presents=%llu",
            app.width, app.height, pixels.size() / 4, static_cast<unsigned long long>(stats.submits),
            static_cast<unsigned long long>(stats.clears), static_cast<unsigned long long>(presentation.presents_succeeded));
    return true;
}
}  // namespace nxrt::android_gfx
