// SPDX-License-Identifier: GPL-3.0-or-later
#include "platform_window.h"
#include "slice.h"
#include "gpu_error_events.h"

#include <cstdio>
#include <cstdlib>
#include <chrono>
#include <thread>

#include "nxrt/diag.h"
#include "nxrt/ftrace.h"
#include "nxrt/gauge.h"
#include "nxrt/ipc.h"
#include "nxrt/services.h"
#include "nxrt/services_api.h"

namespace {
uint32_t attempted_presents = 0;
VKAPI_ATTR VkResult VKAPI_CALL reject_submit(VkQueue, uint32_t, const VkSubmitInfo2*, VkFence) {
    return VK_ERROR_DEVICE_LOST;
}
VKAPI_ATTR VkResult VKAPI_CALL reject_present(VkQueue, const VkPresentInfoKHR*) {
    ++attempted_presents;
    return VK_ERROR_SURFACE_LOST_KHR;
}
}  // namespace

int main() {
    if (!std::getenv("VK_DRIVER_FILES")) {
        std::fputs("FAIL: explicitly select a software Vulkan ICD with VK_DRIVER_FILES\n", stderr);
        return 1;
    }
    nxrt::ft::start_from_config();
    std::atexit(nxrt::ft::stop);
    nxrt::hitch_start();
    std::atexit(nxrt::hitch_stop);
    nxrt::soak_start();
    std::atexit(nxrt::soak_stop);
    nxrt::ft::mark("android.graphics.begin");
    std::string error;
    nxrt::gfx::DeviceDesc description;
    description.headless = 0;
    description.validation = 1;
    if (nxrt::gfx::Device::create(description, &error)) {
        std::fputs("FAIL: device created without an attached platform surface\n", stderr);
        return 1;
    }
    nxrt::gfx::DeviceLossSubscription old_subscription;
    std::shared_ptr<uint32_t> old_notifications;
    nxrt::services::register_am();
    auto proxy_service = nxrt::ipc::make_service("appletOE");
    nxrt::ipc::Request request;
    nxrt::ipc::Response response;
    if (!proxy_service || proxy_service->handle(request, response) || response.out_objects.size() != 1) return 1;
    auto proxy = response.out_objects[0];
    request.cmd = 20;
    response = {};
    if (proxy->handle(request, response) || response.out_objects.size() != 1) return 1;
    auto functions = response.out_objects[0];
    auto error_event = [&]() {
        nxrt::ipc::Request query;
        query.cmd = 130;
        nxrt::ipc::Response reply;
        if (functions->handle(query, reply) || reply.out_copy.size() != 1) return uint32_t{0};
        return reply.out_copy[0];
    };
    auto signaled = [](uint32_t handle, bool expected) {
        const auto event = nxrt::kernel::handle_as<nxrt::kernel::KEvent>(handle);
        if (!event || event->writable || !event->state) return false;
        int32_t index = -1;
        const auto result = nxrt::kernel::wait_synchronization(&handle, 1, 0, &index);
        return expected ? result == 0 && index == 0 : result == nxrt::kernel::kTimedOut;
    };
    uint32_t old_error_event = 0;
    for (uint32_t width : {64u, 96u}) {
        if (!nxrt::android_gfx::attach_test_surface(width, 48, &error)) return 1;
        auto device = nxrt::gfx::Device::create(description, &error);
        if (!device) {
            std::fprintf(stderr, "FAIL: production Vulkan device: %s\n", error.c_str());
            return 1;
        }
        auto gpu_errors = std::make_unique<nxrt::android_gfx::GpuErrorEvents>(*device);
        const auto guest_error = error_event();
        if (!signaled(guest_error, false)) return 1;
        auto notifications = std::make_shared<uint32_t>(0);
        auto subscription = device->on_device_lost([notifications] { ++*notifications; });
        uint32_t removed_notifications = 0;
        auto removed = device->on_device_lost([&removed_notifications] { ++removed_notifications; });
        removed.reset();
        bool callback_saw_lost = false;
        auto snapshot = device->on_device_lost([&] { callback_saw_lost = device->device_lost(); });
        for (const VkResult result : {VK_SUCCESS, VK_TIMEOUT, VK_ERROR_SURFACE_LOST_KHR, VK_ERROR_OUT_OF_DEVICE_MEMORY}) {
            if (device->observe_result(result, "injected non-loss result") != result) return 1;
        }
        if (device->device_lost() || *notifications || removed_notifications || !signaled(guest_error, false)) return 1;
        if (nxrt::android_gfx::detach_window(&error)) {
            std::fputs("FAIL: detached a window with a live Vulkan surface\n", stderr);
            return 1;
        }
        nxrt::gfx::RendererDesc rendering;
        rendering.present_mode = nxrt::gfx::PresentMode::Fifo;
        auto renderer = nxrt::gfx::Renderer::create(*device, rendering, &error);
        if (!renderer || !nxrt::android_gfx::check_nvn_presentation(*device, *renderer, &error)) {
            std::fprintf(stderr, "FAIL: production NVN presentation slice: %s\n", error.c_str());
            return 1;
        }
        const auto validation = device->validation_stats();
        std::printf("PASS: NVN slice %ux48 presents=%llu validation_enabled=%d errors=%llu warnings=%llu\n", width,
                    static_cast<unsigned long long>(renderer->stats().presents_succeeded), device->validation_enabled(),
                    static_cast<unsigned long long>(validation.errors), static_cast<unsigned long long>(validation.warnings));
        if (validation.errors) return 1;
        const auto successful = renderer->stats().presents_succeeded;
        nxrt::gfx::FrameInfo frame;
        if (!renderer->begin_frame(&frame)) return 1;
        if (renderer->suspend_surface(&error)) {
            std::fputs("FAIL: suspended an acquired frame\n", stderr);
            return 1;
        }
        const auto submit = vkQueueSubmit2;
        const auto present = vkQueuePresentKHR;
        attempted_presents = 0;
        vkQueuePresentKHR = reject_present;
        if (width == 64) vkQueueSubmit2 = reject_submit;
        renderer->end_frame();
        vkQueueSubmit2 = submit;
        vkQueuePresentKHR = present;
        const bool expected_loss = width == 64;
        if (device->device_lost() != expected_loss || *notifications != (expected_loss ? 1u : 0u) ||
            callback_saw_lost != expected_loss || removed_notifications || !signaled(guest_error, expected_loss)) {
            std::fputs("FAIL: device-loss subscription confused device loss with another result or retained an expired listener\n", stderr);
            return 1;
        }
        if (expected_loss) {
            const auto late_error = error_event();
            if (!signaled(late_error, true)) return 1;
            nxrt::kernel::handle_close(late_error);
            auto late_notifications = std::make_shared<uint32_t>(0);
            const auto late = device->on_device_lost([late_notifications] { ++*late_notifications; });
            device->observe_result(VK_ERROR_DEVICE_LOST, "duplicate injected loss");
            if (*notifications != 1 || *late_notifications != 1) {
                std::fputs("FAIL: loss subscription missed the sticky snapshot or notified twice\n", stderr);
                return 1;
            }
        }
        if (old_notifications && *old_notifications != 1) {
            std::fputs("FAIL: a new Device notified the previous Device's subscription\n", stderr);
            return 1;
        }
        if (old_error_event && !signaled(old_error_event, true)) return 1;
        if (renderer->swapchain_ready() || renderer->stats().presents_succeeded != successful ||
            attempted_presents != (width == 64 ? 0u : 1u)) {
            std::fputs("FAIL: GPU failure produced success/readiness or presented an unsignalled submission\n", stderr);
            return 1;
        }
        std::printf("PASS: injected %s revokes readiness, successful-present counter unchanged\n",
                    width == 64 ? "submit failure" : "surface loss");
        if (width == 64 && renderer->begin_frame(&frame)) {
            std::fputs("FAIL: renderer reused the unsignalled fence after failed submission\n", stderr);
            return 1;
        }
        if (expected_loss) {
            if (renderer->suspend_surface(&error)) {
                std::fputs("FAIL: device loss was disguised as recoverable surface suspension\n", stderr);
                return 1;
            }
        } else {
            const auto native_device = device->device();
            const auto presents = renderer->stats().presents_succeeded;
            std::vector<uint8_t> canceled_capture{42};
            renderer->capture_next_frame(&canceled_capture, nullptr, nullptr);
            if (!renderer->suspend_surface(&error) || renderer->headless() || device->headless() ||
                device->surface() || renderer->swapchain_ready() || renderer->capture_pending() ||
                renderer->begin_frame(&frame) || canceled_capture != std::vector<uint8_t>{42} ||
                !signaled(guest_error, false) || !nxrt::android_gfx::detach_window(&error) ||
                renderer->resume_surface(&error)) {
                std::fputs("FAIL: suspended presentation fabricated readiness, capture, headless mode or a fault\n", stderr);
                return 1;
            }
            if (!nxrt::android_gfx::attach_test_surface(width + 32, 64, &error) ||
                !renderer->resume_surface(&error) || device->device() != native_device ||
                renderer->stats().presents_succeeded != presents ||
                !nxrt::android_gfx::check_nvn_presentation(*device, *renderer, &error) ||
                !signaled(guest_error, false) || device->device_lost() || *notifications) {
                std::fprintf(stderr, "FAIL: retained renderer/device did not recover real pixels: %s\n", error.c_str());
                return 1;
            }
            std::puts("PASS: real pixels after surface loss/detach/replacement on the same renderer/device; AM source unchanged");
        }
        if (device->validation_stats().errors) return 1;
        renderer.reset();
        snapshot.reset();
        gpu_errors.reset();
        if (error_event()) return 1;
        device.reset();
        if (old_error_event) nxrt::kernel::handle_close(old_error_event);
        old_error_event = guest_error;
        old_subscription = std::move(subscription);
        old_notifications = notifications;
        if (!nxrt::android_gfx::detach_window(&error)) return 1;
    }
    nxrt::kernel::handle_close(old_error_event);
    nxrt::services::amctl::set_gpu_error_event_provider({});
    std::puts("PASS: real AM GPU-error handles track only their Device loss, latch for late clients and refuse revoked sources");
    std::puts("PASS: genuine device-loss observation, filtering, unsubscribe, reentrant snapshot, late subscription and Device lifetime isolation");
    nxrt::ft::mark("android.graphics.pass");
    if (nxrt::diag_frame_count() != 6) {
        std::fputs("FAIL: production frame notifications did not count the six verified presents\n", stderr);
        return 1;
    }
    if (nxrt::diag_thread_dump().find("frame times") == std::string::npos) {
        std::fputs("FAIL: registered production frame-time report is missing from diagnostics\n", stderr);
        return 1;
    }
    if (std::getenv("NXRT_DIAG_SOAK_CSV"))
        std::this_thread::sleep_for(std::chrono::milliseconds(550));
    std::puts("PASS: real production NVN masked-clear/presentation, software WSI, readback and surface recreation; guest NVN NOT installed");
    return 0;
}
