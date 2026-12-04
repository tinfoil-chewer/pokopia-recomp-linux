// SPDX-License-Identifier: GPL-3.0-or-later
#include "window_handoff.h"
#include "platform_window.h"
#include "nxrt/gfx.h"
#include "nxrt/lifecycle.h"
#include "nxrt/log.h"
#ifdef __ANDROID__
#include <android/native_window.h>
#endif

namespace nxrt::external {
#ifdef __ANDROID__
NativeWindow take_native_window(ANativeWindow* window) {
    return window ? NativeWindow(window, ANativeWindow_release) : NativeWindow{};
}
#endif
WindowTransition SurfaceHandoff::fail(std::string& error, const std::string& message) {
    bound_generation_ = 0;
    error = message;
    NXLOG_E("android.window", "%s", message.c_str());
    return WindowTransition::Failed;
}
WindowTransition SurfaceHandoff::apply(const WindowRequest& request, gfx::Renderer* renderer, std::string& error) {
    std::lock_guard transition(transition_mutex_);
    error.clear();
    if (!mailbox_.begin(request)) return WindowTransition::Superseded;
    if (lifecycle::snapshot().phase != lifecycle::Phase::Suspended)
        return fail(error, "native-window handoff requires acknowledged guest suspension and caller-drained producers");
    if (renderer && renderer->headless()) return fail(error, "native-window handoff requires a windowed Renderer");
    bound_generation_ = 0;
    if (renderer && !renderer->suspend_surface(&error)) return fail(error, "surface suspension failed: " + error);
    if (!android_gfx::detach_window(&error)) return fail(error, "native-window detach failed: " + error);
    if (!request.active()) return WindowTransition::Suspended;
    if (!android_gfx::attach_window(request.window.get(), &error)) return fail(error, "native-window attach failed: " + error);
    bound_generation_ = request.generation;
    if (!renderer) return mailbox_.current(request) ? WindowTransition::Attached : WindowTransition::Superseded;
    if (!renderer->resume_surface(&error)) {
        bound_generation_ = 0;
        return fail(error, "retained surface resume failed: " + error);
    }
    if (!renderer->swapchain_ready()) return fail(error, "retained surface resume did not produce a ready swapchain");
    return mailbox_.acknowledge(request) ? WindowTransition::Ready : WindowTransition::Superseded;
}
WindowTransition SurfaceHandoff::acknowledge_initial(const WindowRequest& request, gfx::Renderer& renderer, std::string& error) {
    std::lock_guard transition(transition_mutex_);
    error.clear();
    if (!mailbox_.current(request)) return WindowTransition::Superseded;
    if (lifecycle::snapshot().phase != lifecycle::Phase::Suspended)
        return fail(error, "initial window acknowledgement requires caller-maintained guest suspension");
    if (bound_generation_ != request.generation || !request.active() || renderer.headless() || !renderer.swapchain_ready())
        return fail(error, "initial window acknowledgement requires the attached generation and a real ready Renderer");
    return mailbox_.acknowledge(request) ? WindowTransition::Ready : WindowTransition::Superseded;
}
}
