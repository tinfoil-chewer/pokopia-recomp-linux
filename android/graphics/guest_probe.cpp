// SPDX-License-Identifier: GPL-3.0-or-later
#include "guest_scene.h"
#include "platform_window.h"
#include "nvn_app.h"
#include "nvn_gpu_internal.h"
#include "astc2bc7.h"
#include "nxrt/ftrace.h"

#include <array>
#include <chrono>
#include <cstdlib>
#include <future>
#include <thread>

namespace {
std::atomic<bool> submit_entered{false}, release_submit{false};
VkResult injected_result = VK_SUCCESS;
VKAPI_ATTR VkResult VKAPI_CALL reject_submission(VkQueue, uint32_t, const VkSubmitInfo2*, VkFence) {
    submit_entered.store(true);
    while (!release_submit.load()) std::this_thread::sleep_for(std::chrono::milliseconds(1));
    return injected_result;
}

bool check_failed_submission(nvnapp::App& app, VkResult failure) {
    auto command = app.make_cmdbuf();
    if (!command) return false;
    const auto buffer = app.make_buffer(64);
    std::memset(buffer.ptr, 0x5a, buffer.size);
    app.api.nvnCommandBufferBeginRecording(command->obj.get());
    app.api.nvnCommandBufferClearBuffer(command->obj.get(), buffer.address, buffer.size, 0x12345678);
    const auto successful = nxrt::nvn::backend_stats().submits;
    auto losses = std::make_shared<std::atomic<uint32_t>>(0);
    const auto subscription = app.dev->on_device_lost([losses] { losses->fetch_add(1); });
    submit_entered.store(false);
    release_submit.store(false);
    injected_result = failure;
    bool recorded = false;
    std::thread submission([&] {
        nxrt::nvn::be::gpu::run_on_render_thread([&] {
            const auto submit = vkQueueSubmit2;
            vkQueueSubmit2 = reject_submission;
            recorded = app.end_and_submit(*command) != 0;
            vkQueueSubmit2 = submit;
        });
    });
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
    while (!submit_entered.load() && std::chrono::steady_clock::now() < deadline)
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    if (!submit_entered.load()) {
        std::fputs("FAIL: fault injection did not reach the native queue before its watchdog\n", stderr);
        std::_Exit(1);
    }
    app.api.nvnQueueFenceSync(app.queue.get(), app.sync.get(), NVN_SYNC_CONDITION_ALL_GPU_COMMANDS_COMPLETE, 0);
    std::promise<NVNsyncWaitResult> result;
    auto pending = result.get_future();
    std::atomic<bool> waiter_started{false};
    std::thread waiter([&] {
        waiter_started.store(true);
        result.set_value(app.api.nvnSyncWait(app.sync.get(), UINT64_MAX));
    });
    while (!waiter_started.load()) std::this_thread::yield();
    std::this_thread::sleep_for(std::chrono::milliseconds(5));
    release_submit.store(true);
    submission.join();
    if (pending.wait_for(std::chrono::seconds(1)) != std::future_status::ready) {
        std::fputs("FAIL: native queue failure stranded an infinite guest sync wait\n", stderr);
        std::_Exit(1);
    }
    const auto waited = pending.get();
    waiter.join();
    NVNqueueErrorInfo untouched{};
    untouched.dummy[0] = 0x73;
    const auto error = app.api.nvnQueueGetError(app.queue.get(), &untouched);
    const bool lost = failure == VK_ERROR_DEVICE_LOST;
    if (!recorded || waited != NVN_SYNC_WAIT_RESULT_FAILED ||
        app.api.nvnSyncWait(app.sync.get(), 0) != NVN_SYNC_WAIT_RESULT_FAILED ||
        error != NVN_QUEUE_GET_ERROR_RESULT_GPU_ERROR_UNKNOWN || untouched.dummy[0] != 0x73 ||
        nxrt::nvn::backend_stats().submits != successful || nxrt::nvn::backend_can_present() ||
        app.dev->device_lost() != lost || losses->load() != (lost ? 1u : 0u) ||
        app.validation().errors ||
        !std::all_of(buffer.ptr, buffer.ptr + buffer.size, [](uint8_t value) { return value == 0x5a; })) {
        std::fputs("FAIL: rejected GPU work completed, hid its queue error, fabricated fault details or corrupted guest memory\n", stderr);
        return false;
    }
    std::puts(lost ? "PASS: NVN device-loss submission fails guest waits without fabricated completion"
                   : "PASS: NVN allocation-failed submission fails guest waits without pretending device loss");
    return true;
}
}  // namespace

int main() {
#ifdef NXRT_VERTEX32_ORACLE
    if (setenv("NXRT_NVN_GPL_ASYNC", "0", 1) != 0) {
        std::fputs("FAIL: could not configure synchronous shader compilation for the pixel oracle\n", stderr);
        return 1;
    }
#endif
    nxrt::nvn::be::gpu::ShadowWriteDependency page;
    page.note(11);
    page.note(12);
    page.note(12);
    if (page.before(12) != 11) {
        std::fputs("FAIL: recording another write erased the unretired shadow-copy dependency\n", stderr);
        return 1;
    }
    page.retire(11);
    if (page.before(12) || page.before(13) != 12) return 1;
    page.note(13);
    if (page.before(13) != 12) return 1;
    page.retire(13);
    page.note(14);
    if (page.before(14) || page.before(15) != 14) return 1;
    std::puts("PASS: shadow dependencies survive same-page writes, duplicate recording and partial retirement");
    struct Trace {
        Trace() { nxrt::ft::start_from_config(); }
        ~Trace() { nxrt::ft::stop(); }
    } trace;
    if (!std::getenv("VK_DRIVER_FILES") || !std::getenv("NXRT_NVN_SHADER_CACHE")) {
        std::fputs("FAIL: explicitly select a software ICD and an isolated asset-free shader-cache directory\n", stderr);
        return 1;
    }
    std::string error;
    if (!nxrt::android_gfx::attach_test_surface(64, 48, &error)) return 1;
    for (int generation = 1; generation <= 2; ++generation) {
        nvnapp::App app;
        nvnapp::App::Opts options;
        options.width = 64;
        options.height = 48;
        options.headless = false;
        if (!app.init(options) || !nxrt::android_gfx::check_guest_nvn(app, &error)) {
            std::fprintf(stderr, "FAIL: production guest NVN: %s %s\n", app.error.c_str(), error.c_str());
            return 1;
        }
#ifdef NXRT_VERTEX32_ORACLE
        if (!nxrt::android_gfx::check_vertex32(app, &error)) {
            std::fprintf(stderr, "FAIL: vertex replay: %s\n", error.c_str());
            return 1;
        }
#endif
        auto command = app.make_cmdbuf();
        if (!command) return 1;
        auto* cb = command->obj.get();
        auto& api = app.api;
        api.nvnCommandBufferBeginRecording(cb);
        const auto before = nxrt::nvn::backend_stats().unsupported_ops;
        api.nvnCommandBufferBindSeparateTextures(cb, NVN_SHADER_STAGE_VERTEX, 0, 0, nullptr);
        api.nvnCommandBufferBindSeparateSamplers(cb, NVN_SHADER_STAGE_VERTEX, 0, 0, nullptr);
        if (nxrt::nvn::backend_stats().unsupported_ops != before) {
            std::fputs("FAIL: zero-count separate binds reported unsupported work\n", stderr);
            return 1;
        }
        const NVNseparateTextureHandle texture{0x12};
        const NVNseparateSamplerHandle sampler{0x34};
        api.nvnCommandBufferBindSeparateTexture(cb, NVN_SHADER_STAGE_VERTEX, 0, NVNseparateTextureHandle{0});
        api.nvnCommandBufferBindSeparateSampler(cb, NVN_SHADER_STAGE_VERTEX, 0, NVNseparateSamplerHandle{0});
        api.nvnCommandBufferBindSeparateTextures(cb, NVN_SHADER_STAGE_VERTEX, 0, 1, &texture);
        api.nvnCommandBufferBindSeparateSamplers(cb, NVN_SHADER_STAGE_VERTEX, 0, 1, &sampler);
        const std::string unsupported = nxrt::nvn::backend_unsupported_report();
        const char* names[] = {"nvnCommandBufferBindSeparateTexture", "nvnCommandBufferBindSeparateSampler",
                               "nvnCommandBufferBindSeparateTextures", "nvnCommandBufferBindSeparateSamplers"};
        for (const char* name : names)
            if (unsupported.find(std::string(name) + ": 1\n") == std::string::npos) {
                std::fprintf(stderr, "FAIL: missing separate-bind unsupported report for %s\n", name);
                return 1;
            }
        if (nxrt::nvn::backend_stats().unsupported_ops != before + 4 || !app.end_and_submit(*command)) {
            std::fputs("FAIL: separate binds silently succeeded or their rejected recording failed\n", stderr);
            return 1;
        }
        app.finish();
        std::puts("PASS: nonempty separate binds report all four unsupported operations; zero-count binds remain no-ops");
        if (!check_failed_submission(app, generation == 1 ? VK_ERROR_OUT_OF_DEVICE_MEMORY : VK_ERROR_DEVICE_LOST)) return 1;
        app.shutdown();
        if (nxrt::nvn::backend_installed() || nxrt::nvn::backend_can_present()) {
            std::fputs("FAIL: NVN readiness survived backend teardown\n", stderr);
            return 1;
        }
        std::printf("PASS: NVN backend generation %d\n", generation);
    }
    if (!nxrt::android_gfx::detach_window(&error)) return 1;
    std::array<uint8_t, 16> compressed{}, output{};
    compressed[0] = 0x7f;
    a2b_input format{A2B_BC3_UNORM, 4, 4, 4, 4};
    a2b_format returned = A2B_ASTC_UNORM;
    if (a2b_transcode(&format, compressed.data(), compressed.size(), nullptr, &returned, output.data(), output.size(), nullptr) != A2B_OK ||
        returned != format.format || output != compressed) {
        std::fputs("FAIL: native BC passthrough changed compressed data or its format\n", stderr);
        return 1;
    }
    format.format = A2B_ASTC_UNORM;
    output.fill(0x55);
    if (a2b_transcode(&format, compressed.data(), compressed.size(), nullptr, &returned, output.data(), output.size(), nullptr) != A2B_ERR_UNSUPPORTED ||
        !std::all_of(output.begin(), output.end(), [](uint8_t value) { return value == 0x55; })) {
        std::fputs("FAIL: unavailable CPU BC7 encoder fabricated successful compressed output\n", stderr);
        return 1;
    }
    std::puts("PASS: native BC passthrough; unavailable CPU BC7 encoding rejected without fabricated output");
    std::puts("PASS: real NVN bootstrap/entrypoints/command replay/clear/swapchain/readback; game shader compatibility NOT established");
}
