// SPDX-License-Identifier: GPL-3.0-or-later
#include "nxrt/dispatch.h"
#include "nxrt/kernel.h"
#include "nxrt/lifecycle.h"
#include "nxrt/memory.h"
#include "nxrt/nxmodule.h"
#include "nxrt/services.h"
#include "nxrt/services_api.h"
#include "nxrt/svc.h"
#include "../../../runtime/tests/test_framework.h"
#include <atomic>
#include <chrono>
#include <cfenv>
#include <mutex>
#include <thread>

NXTEST_GROUP(lifecycle)
namespace nxrt::services { void am_reset(); }
namespace {
namespace life = nxrt::lifecycle;
namespace k = nxrt::kernel;
template<class Fn> bool until(Fn fn) {
    const auto end = std::chrono::steady_clock::now() + std::chrono::seconds(5);
    while (!fn()) {
        if (std::chrono::steady_clock::now() >= end) return false;
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    return true;
}
std::mutex callback_mutex;
std::atomic<bool> entered{false}, drain{false}, rejected_unwind{false};
void locked_callback(Ctx* c) {
    std::lock_guard lock(callback_mutex);
    const auto saved = life::boundary_state();
    {
        life::Boundary nested;
        rejected_unwind = !life::restore_boundary_state(saved);
        entered = true;
        while (!drain.load()) std::this_thread::yield();
        nx_guest_checkpoint(c); // must defer while both real mutex and host callback are active
    }
    c->x[0] = 42;
}
}

NXTEST(protected_callback_drains_and_releases_mutex_before_acknowledgement) {
    REQUIRE(nxrt::mem::init());
    const auto thunk = nxrt::hle_register("lifecycle-locked", locked_callback);
    std::atomic<bool> returned{false};
    std::atomic<bool> fp_preserved{false};
    std::thread worker([&] {
        const auto h = k::main_thread_adopt(0x100000, "lifecycle-callback");
        if (!h) return;
        std::fesetround(FE_DOWNWARD);
        std::feclearexcept(FE_ALL_EXCEPT);
        std::feraiseexcept(FE_INEXACT);
        nxrt::dispatch_call(k::current_ctx(), thunk);
        fp_preserved = std::fegetround() == FE_DOWNWARD && (std::fetestexcept(FE_INEXACT) != 0);
        returned = k::current_ctx()->x[0] == 42;
        k::main_thread_release();
    });
    const bool ready = until([] { return entered.load(); });
    const auto generation = life::set_suspended(true);
    const bool pending = !life::wait_suspended(generation, 10);
    drain = true;
    const bool ack = life::wait_suspended(generation, 5000);
    const bool withheld = !returned.load();
    const bool unlocked = callback_mutex.try_lock();
    if (unlocked) callback_mutex.unlock();
    life::set_suspended(false);
    worker.join();
    CHECK(ready && pending && ack && withheld && unlocked && returned.load() && rejected_unwind.load() && fp_preserved.load());
    CHECK_EQ(life::snapshot().participants, size_t{0});
    k::kernel_reset();
    nxrt::hle_clear();
    nxrt::mem::shutdown();
}

NXTEST(audited_wait_wakeup_and_new_participant_cannot_escape_a_closed_generation) {
    REQUIRE(nxrt::mem::init());
    nxrt::svc_init();
    nxrt::services::ServiceEvent signal(false);
    const uint32_t signal_handle = signal.new_handle();
    const auto list = nxrt::mem::alloc_kernel(0x1000);
    *reinterpret_cast<uint32_t*>(list) = signal_handle;
    std::atomic<bool> returned{false}, new_entered{false};
    std::thread waiter([&] {
        const auto h = k::main_thread_adopt(0x100000, "lifecycle-wait");
        if (!h) return;
        auto* c = k::current_ctx();
        c->x[1] = list;
        c->x[2] = 1;
        c->x[3] = ~uint64_t{0};
        nxrt::svc_dispatch(c, 0x18);
        returned = c->x[0] == k::kOk && c->x[1] == 0;
        k::main_thread_release();
    });
    const bool waiting = until([] { return life::snapshot().waiting == 1; });
    const auto generation = life::set_suspended(true);
    const bool ack_wait = life::wait_suspended(generation, 5000);
    signal.signal();
    const bool parked = until([] { return life::snapshot().parked == 1; });
    std::thread newcomer([&] {
        const auto h = k::main_thread_adopt(0x100000, "lifecycle-new");
        if (!h) return;
        new_entered = true;
        k::main_thread_release();
    });
    const bool registered = until([] { return life::snapshot().participants == 2; });
    const bool ack_new = life::wait_suspended(generation, 5000);
    const bool withheld = !returned.load() && !new_entered.load();
    life::set_suspended(false);
    waiter.join();
    newcomer.join();
    CHECK(waiting && ack_wait && parked && registered && ack_new && withheld);
    CHECK(returned.load() && new_entered.load());
    CHECK(!life::wait_suspended(generation, 0));
    CHECK_EQ(life::snapshot().participants, size_t{0});
    k::kernel_reset();
    nxrt::mem::shutdown();
}

NXTEST(focus_policy_requires_instrumented_modules_and_distinguishes_home_from_focus_loss) {
    namespace am = nxrt::services::amctl;
    nxrt::services::am_reset();
    nxrt::nxmodules_clear();
    am::set_host_state(true, true, true);
    CHECK_EQ(am::set_focus_handling_mode(0, 0, 1), k::kNotImplemented);
    NxModule module{};
    module.name = "lifecycle-data-only";
    module.base = 0x100000;
    module.text_end = module.base + 4;
    REQUIRE(nxrt::nxmodule_register(nullptr, &module, nxrt::kAbiVersion, 1).ok());
    CHECK_EQ(am::set_focus_handling_mode(1, 1, 0), k::kOk);
    NxModule late = module;
    late.name = "lifecycle-late";
    late.index = 1;
    late.base += 0x1000;
    late.text_end += 0x1000;
    CHECK(!nxrt::nxmodule_register(nullptr, &late, nxrt::kAbiVersion).ok());
    CHECK(!nxrt::nxmodule_register(nullptr, &late, nxrt::kAbiVersion, 2).ok());
    CHECK(nxrt::nxmodule_by_index(1) == nullptr);
    CHECK(nxrt::nxmodule_register(nullptr, &late, nxrt::kAbiVersion, 1).ok());
    CHECK_EQ(am::set_out_of_focus_suspending(false), k::kOk);
    am::set_host_state(false, false, false);
    CHECK(life::snapshot().phase == life::Phase::Running);
    CHECK_EQ(am::set_focus_handling_mode(0, 0, 1), k::kOk);
    CHECK(life::snapshot().phase == life::Phase::Suspended);
    am::set_host_state(true, false, true);
    CHECK(life::snapshot().phase == life::Phase::Running);
    CHECK_EQ(am::set_out_of_focus_suspending(true), k::kOk);
    CHECK(life::snapshot().phase == life::Phase::Suspended);
    am::set_host_state(true, true, true);
    CHECK(life::snapshot().phase == life::Phase::Running);
    CHECK_EQ(am::set_focus_handling_mode(2, 0, 1), k::kInvalidCombination);
    nxrt::services::am_reset();
    nxrt::nxmodules_clear();
}

NXTEST(exiting_participant_drains_kernel_completion_before_suspend_acknowledgement) {
    REQUIRE(nxrt::mem::init());
    std::atomic<uint32_t> handle{0};
    std::atomic<bool> release{false};
    std::thread worker([&] {
        handle = k::main_thread_adopt(0x100000, "lifecycle-exit");
        while (!release.load()) std::this_thread::yield();
        k::main_thread_release();
    });
    const bool ready = until([&] { return handle.load() && life::snapshot().participants == 1; });
    const auto generation = life::set_suspended(true);
    const bool pending = !life::wait_suspended(generation, 10);
    release = true;
    const bool ack = life::wait_suspended(generation, 5000);
    const auto exited = k::handle_as<k::KThread>(handle.load());
    CHECK(ready && pending && ack && exited && exited->exited.load());
    CHECK_EQ(life::snapshot().participants, size_t{0});
    life::set_suspended(false);
    worker.join();
    k::kernel_reset();
    nxrt::mem::shutdown();
}
