// SPDX-License-Identifier: GPL-3.0-or-later
// Shared host display clock, extracted from vi_nv.cpp's upstream 60 Hz event.
#include "nxrt/services.h"
#include "nxrt/services_api.h"
#include "nxrt/log.h"
#include <chrono>
#include <condition_variable>
#include <mutex>
#include <thread>

namespace nxrt::services::viapi {
namespace {
struct DisplayClock {
    std::mutex mutex;
    std::condition_variable changed;
    ServiceEvent event;
    bool stop = false;
    std::thread worker;

    void reset() {
        std::thread previous;
        {
            std::lock_guard lock(mutex);
            stop = true;
            changed.notify_all();
            previous = std::move(worker);
        }
        if (previous.joinable()) previous.join();
        std::lock_guard lock(mutex);
        event = ServiceEvent{};
        stop = false;
    }
    ~DisplayClock() { reset(); }
};
DisplayClock& clock() {
    static DisplayClock value;
    return value;
}
}

uint32_t display_vsync_handle() {
    auto& state = clock();
    std::lock_guard lock(state.mutex);
    if (!state.worker.joinable()) {
        state.worker = std::thread([&state] {
            std::unique_lock lock(state.mutex);
            while (!state.stop) {
                if (state.changed.wait_for(lock, std::chrono::microseconds(16667), [&state] { return state.stop; }))
                    break;
                state.event.signal();
            }
        });
        NXLOG_I("vi", "display vsync: upstream host 60 Hz event started");
    }
    return state.event.new_handle();
}

void reset_display_vsync() { clock().reset(); }
}
