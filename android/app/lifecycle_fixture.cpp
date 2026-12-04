// SPDX-License-Identifier: GPL-3.0-or-later
#include "lifecycle_fixture.h"
#include "nxrt/lifecycle.h"
#include "nxrt/log.h"
#include "nxrt/services_api.h"
#include <chrono>
#include <mutex>
#include <thread>

namespace {
namespace lc = nxrt::lifecycle;
namespace am = nxrt::services::amctl;
using Clock = std::chrono::steady_clock;
std::mutex state_mutex, text_mutex;
bool resumed = false, focused = false, surface = false;
std::string status = "Starting generated NSO bootstrap...";

bool stop_and_disable_locked(uint64_t stop) {
    __atomic_store_n(reinterpret_cast<uint32_t*>(stop), 1u, __ATOMIC_RELEASE);
    // Both policies must be off before joining: queued Activity snapshots may
    // arrive after this call, but cannot re-close the gate during guest teardown.
    const uint32_t focus_result = am::set_focus_handling_mode(1, 1, 0);
    const uint32_t suspend_result = am::set_out_of_focus_suspending(false);
    return focus_result == 0 && suspend_result == 0;
}

bool parked_counter(uint64_t generation, uint64_t address, uint64_t& value) {
    // Serialize only the short read with *all* fixture host-state submissions. A
    // snapshot alone cannot prevent an Activity resume racing a non-atomic guest STR.
    std::lock_guard lock(state_mutex);
    const auto s = lc::snapshot();
    if (s.generation != generation || s.phase != lc::Phase::Suspended ||
        s.participants != 1 || s.parked != 1 || s.waiting || s.critical)
        return false;
    value = *reinterpret_cast<const uint64_t*>(address);
    return true;
}
}

void fixture_host_state(bool r, bool f, bool s) {
    std::lock_guard lock(state_mutex);
    resumed = r;
    focused = f;
    surface = s;
    am::set_host_state(r, f, s);
}
void fixture_publish(const std::string& text) {
    std::lock_guard lock(text_mutex);
    status = text;
    NXLOG_I("synthetic", "%s", text.c_str());
}
std::string fixture_status() {
    std::lock_guard lock(text_mutex);
    return status;
}
bool fixture_enable_policy() {
    std::lock_guard lock(state_mutex);
    am::set_host_state(resumed, focused, surface);
    return am::set_focus_handling_mode(0, 0, 1) == 0 &&
           am::set_out_of_focus_suspending(true) == 0;
}

bool fixture_lifecycle_cycle(uint64_t counter, uint64_t stop, bool automated,
                             std::string& evidence, uint64_t& preserved) {
    const auto fail = [&](const char* why) {
        evidence = why;
        std::lock_guard lock(state_mutex);
        if (!stop_and_disable_locked(stop)) evidence += "; AM cleanup policy rejected";
        return false;
    };
    if (automated) fixture_host_state(true, true, true);
    const auto running_deadline = Clock::now() + std::chrono::seconds(5);
    while (lc::snapshot().phase != lc::Phase::Running) {
        if (Clock::now() >= running_deadline) return fail("initial foreground timed out");
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
    // Do not inspect the counter while Running; the acknowledged read below
    // establishes that the real generated loop advanced.
    std::this_thread::sleep_for(std::chrono::milliseconds(250));
    fixture_publish("READY: generated CPU-only indirect loop running; background Activity for >=1 second, then resume within 60 seconds.");
    if (automated) fixture_host_state(false, false, false);
    const auto pause_deadline = Clock::now() + std::chrono::seconds(60);
    uint64_t generation = 0;
    for (;;) {
        const auto s = lc::snapshot();
        if (s.phase != lc::Phase::Running) {
            generation = s.generation;
            break;
        }
        if (Clock::now() >= pause_deadline) return fail("Activity pause request timed out");
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
    if (!lc::wait_suspended(generation, 5000)) return fail("suspension acknowledgement timed out");
    uint64_t first = 0, second = 0;
    if (!parked_counter(generation, counter, first) || first == 0)
        return fail("pause did not acknowledge a parked, advancing instrumented CPU loop");
    std::this_thread::sleep_for(std::chrono::milliseconds(250));
    if (!parked_counter(generation, counter, second) || first != second)
        return fail("acknowledged pause counter changed or pause was shorter than 250 ms");
    preserved = first;
    fixture_publish("PAUSED: acknowledged generated loop; counter preserved=" + std::to_string(first) +
                    "; generation=" + std::to_string(generation) + "; parked=1 waiting=0 critical=0");
    if (automated) fixture_host_state(true, true, true);
    const auto resume_deadline = Clock::now() + std::chrono::seconds(60);
    while (lc::snapshot().phase != lc::Phase::Running) {
        if (Clock::now() >= resume_deadline) return fail("Activity resume timed out");
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(250));
    {
        std::lock_guard lock(state_mutex);
        if (lc::snapshot().phase != lc::Phase::Running) {
            // Avoid calling fail() while holding the submission lock.
            evidence = "Activity paused again before stop";
        } else {
            if (!stop_and_disable_locked(stop)) {
                evidence = "AM cleanup policy rejected";
                return false;
            }
            evidence = "pause generation=" + std::to_string(generation) +
                       "; preserved counter=" + std::to_string(first);
            return true;
        }
    }
    return fail("Activity paused again before stop");
}
