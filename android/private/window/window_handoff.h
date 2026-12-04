// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include <condition_variable>
#include <cstdint>
#include <memory>
#include <mutex>
#include <string>

struct ANativeWindow;
namespace nxrt::gfx { class Renderer; }

namespace nxrt::external {
using NativeWindow = std::shared_ptr<ANativeWindow>;
// Android only: consumes the reference returned by ANativeWindow_fromSurface, including on allocation failure.
#ifdef __ANDROID__
NativeWindow take_native_window(ANativeWindow* window);
#endif

struct WindowRequest {
    uint64_t owner = 0, generation = 0;
    NativeWindow window;
    bool resumed = false, focused = false;
    bool active() const { return window && resumed && focused; }
};
struct WindowStatus {
    uint64_t generation = 0, acknowledged = 0;
    bool active = false, ready = false;
};

class SurfaceHandoff;
class WindowMailbox {
public:
    // Claim once per Activity instance. Late callbacks/close from an older owner cannot revoke its replacement.
    uint64_t claim();
    bool publish(uint64_t owner, NativeWindow window, bool resumed, bool focused);
    bool close(uint64_t owner);
    WindowRequest snapshot() const;
    WindowRequest wait(uint64_t observed_generation, uint32_t timeout_ms);
    WindowStatus status() const;
    bool current(const WindowRequest& request) const;
private:
    friend class SurfaceHandoff;
    bool begin(const WindowRequest& request);
    bool acknowledge(const WindowRequest& request);
    mutable std::mutex mutex_;
    std::condition_variable changed_;
    WindowRequest requested_;
    uint64_t next_owner_ = 0, acknowledged_ = 0;
    bool ready_ = false;
};

enum class WindowTransition { Failed, Superseded, Suspended, Attached, Ready };

// One serialized non-guest controller schedules this on the Renderer's owning worker.
// With a production NVN backend, use backend_surface_control. UI only publishes to the mailbox.
// Before either operation: deactivate audio, request suspension, wait_suspended successfully,
// and drain every non-participant rendering/present producer. The lifecycle gate alone cannot
// prove quiescence of embedding-owned threads. Never resume guests/audio after failure or supersession.
class SurfaceHandoff {
public:
    explicit SurfaceHandoff(WindowMailbox& mailbox) : mailbox_(mailbox) {}
    // null Renderer is initial attachment only, before Device creation. It cannot acknowledge readiness.
    WindowTransition apply(const WindowRequest& request, gfx::Renderer* renderer, std::string& error);
    // After an Attached result, create the real Device/Renderer before acknowledging initial readiness.
    WindowTransition acknowledge_initial(const WindowRequest& request, gfx::Renderer& renderer, std::string& error);
private:
    WindowTransition fail(std::string& error, const std::string& message);
    WindowMailbox& mailbox_;
    std::mutex transition_mutex_;
    uint64_t bound_generation_ = 0;
};
}
