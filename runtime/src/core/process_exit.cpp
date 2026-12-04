// SPDX-License-Identifier: GPL-3.0-or-later
#ifndef _WIN32
#include "nxrt/process_exit.h"
#include "process_exit_state.h"
#include "nxrt/kernel.h"
#include "nxrt/log.h"
#include "nxrt/services_api.h"
#include "nxrt/svc.h"
#include <condition_variable>
#include <cstdlib>
#include <mutex>
#include <system_error>
#include <thread>

namespace nxrt::process_exit {
namespace {
struct Controller {
    std::mutex mutex;
    std::condition_variable changed;
    detail::State state;
    Provider provider;
    bool stopping = false;
    std::thread watchdog, preparation;
    void watch() {
        std::unique_lock guard(mutex);
        while (!stopping) {
            state.poll();
            if (const auto reason = state.reason()) {
                changed.notify_all();
                const auto target = provider;
                guard.unlock();
                target.terminate(*reason, target.user);
                std::_Exit(127); // A returning provider is a fatal embedding contract violation.
            }
            if (const auto deadline = state.deadline()) changed.wait_until(guard, *deadline);
            else changed.wait(guard);
        }
    }
    void prepare() {
        std::unique_lock guard(mutex);
        changed.wait(guard, [&] { return stopping || state.reason().has_value(); });
        if (stopping) return;
        const auto target = provider;
        const auto reason = *state.reason();
        guard.unlock();
        target.prepare(reason, target.user);
    }
};
Controller& controller() {
    // The watchdog must survive atexit cleanup, which can itself block.
    static auto* value = new Controller;
    return *value;
}
uint32_t unavailable() {
    NXLOG_W("process", "Exit control unavailable: no own-process termination provider");
    return kernel::kNotImplemented;
}
void exit_process_svc(Ctx* context) { svc_ret(context, exit_guest()); }
}

bool install(Provider provider) {
    if (!provider.terminate) {
        NXLOG_E("process", "Refusing an exit provider without process termination");
        return false;
    }
    auto& c = controller();
    std::unique_lock guard(c.mutex);
    if (c.provider.terminate)
        return c.provider.terminate == provider.terminate && c.provider.prepare == provider.prepare &&
               c.provider.user == provider.user && !c.stopping;
    c.provider = provider;
    try {
        c.watchdog = std::thread([&c] { c.watch(); });
        if (provider.prepare) c.preparation = std::thread([&c] { c.prepare(); });
    } catch (const std::system_error& error) {
        c.stopping = true;
        guard.unlock();
        c.changed.notify_all();
        if (c.watchdog.joinable()) c.watchdog.join();
        NXLOG_E("process", "Exit watchdog creation failed: %s", error.what());
        return false;
    }
    svc_register(0x07, exit_process_svc);
    return true;
}
uint32_t lock() {
    auto& c = controller();
    std::unique_lock guard(c.mutex);
    if (!c.provider.terminate || c.stopping) { guard.unlock(); return unavailable(); }
    c.state.lock();
    return 0;
}
uint32_t unlock() {
    auto& c = controller();
    std::unique_lock guard(c.mutex);
    if (!c.provider.terminate || c.stopping) { guard.unlock(); return unavailable(); }
    c.state.unlock();
    c.changed.notify_all();
    return 0;
}
uint32_t request_host_exit() {
    auto& c = controller();
    bool notify;
    {
        std::unique_lock guard(c.mutex);
        if (!c.provider.terminate || c.stopping) { guard.unlock(); return unavailable(); }
        notify = c.state.request_host();
        c.changed.notify_all();
    }
    // Never hold the controller mutex while acquiring the applet-message mutex.
    if (notify) services::amctl::notify_exit_request();
    return 0;
}
uint32_t exit_guest() {
    auto& c = controller();
    std::unique_lock guard(c.mutex);
    if (!c.provider.terminate || c.stopping) { guard.unlock(); return unavailable(); }
    c.state.exit_guest();
    c.changed.notify_all();
    for (;;) c.changed.wait(guard);
}
} // namespace nxrt::process_exit
#endif
