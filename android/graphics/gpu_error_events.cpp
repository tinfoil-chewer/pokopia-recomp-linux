// SPDX-License-Identifier: GPL-3.0-or-later
#include "gpu_error_events.h"
#include "nxrt/services.h"
#include "nxrt/services_api.h"

#include <atomic>
#include <mutex>

namespace nxrt::android_gfx {

struct GpuErrorEvents::State {
    std::mutex requests;
    std::atomic<bool> active{true};
    services::ServiceEvent event{false};
};

GpuErrorEvents::GpuErrorEvents(gfx::Device& device) : state_(std::make_shared<State>()) {
    subscription_ = device.on_device_lost([state = state_] {
        if (state->active.load(std::memory_order_acquire)) state->event.signal();
    });
    services::amctl::set_gpu_error_event_provider([state = state_](uint32_t* handle) {
        std::lock_guard lock(state->requests);
        if (!state->active.load(std::memory_order_acquire)) return kernel::kNotImplemented;
        const auto created = state->event.new_handle();
        if (!created) return kernel::kOutOfHandles;
        *handle = created;
        return uint32_t{0};
    });
}

GpuErrorEvents::~GpuErrorEvents() {
    {
        std::lock_guard lock(state_->requests);
        state_->active.store(false, std::memory_order_release);
    }
    subscription_.reset();
    // Leave only a refusing source, rather than unregistering a newer Device's binding.
}

}  // namespace nxrt::android_gfx
