// SPDX-License-Identifier: GPL-3.0-or-later
#include "test_framework.h"
#include "nxrt/dispatch.h"
#include "nxrt/kernel.h"
#include "nxrt/lifecycle.h"
#include "nxrt/memory.h"
#include "nxrt/svc.h"

#include <atomic>
#include <chrono>
#include <thread>

NXTEST_GROUP(svc_sleep)

namespace {
namespace k = nxrt::kernel;
namespace life = nxrt::lifecycle;
using Clock = std::chrono::steady_clock;
constexpr int64_t kMs = 1000000;

struct Environment {
    bool ready = nxrt::mem::init();
    Environment() { nxrt::svc_init(); nxrt::svc_reset_counters(); }
    ~Environment() {
        k::set_blocked_hook(0, nullptr);
        life::set_suspended(false);
        k::kernel_reset();
        nxrt::fn_clear();
        nxrt::hle_clear();
        nxrt::mem::shutdown();
    }
};

template<class Fn> bool until(Fn fn) {
    const auto deadline = Clock::now() + std::chrono::seconds(5);
    while (!fn()) {
        if (Clock::now() >= deadline) return false;
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    return true;
}

bool worker_registers, worker_durations;
void sleep_worker(Ctx* c) {
    worker_registers = worker_durations = true;
    for (int64_t ns : {kMs, int64_t{80000}, int64_t{0}, int64_t{-1}, int64_t{-2}}) {
        c->x[0] = static_cast<uint64_t>(ns);
        c->x[1] = 0x123456789abcdef0ull;
        c->x[30] = 0xabcdef0123456789ull;
        const auto start = Clock::now();
        nxrt::svc_dispatch(c, 0x0B);
        const auto elapsed = std::chrono::duration_cast<std::chrono::nanoseconds>(Clock::now() - start).count();
        worker_registers &= c->x[0] == static_cast<uint64_t>(ns) &&
            c->x[1] == 0x123456789abcdef0ull && c->x[30] == 0xabcdef0123456789ull;
        worker_durations &= ns <= 0 || elapsed >= ns;
    }
}

std::atomic<bool> hook_entered{false}, release_hook{false}, hook_active{false};
std::atomic<unsigned> hook_calls{0};
void blocked_hook() {
    if (hook_calls.fetch_add(1) != 0) return;
    hook_active = life::snapshot().waiting == 0;
    hook_entered = true;
    while (!release_hook.load()) std::this_thread::yield();
}

std::atomic<bool> nested_entered{false}, nested_returned{false}, release_callback{false};
void protected_sleeper(Ctx* c) {
    nested_entered = true;
    c->x[0] = 50 * kMs;
    nxrt::svc_dispatch(c, 0x0B);
    nested_returned = true;
    while (!release_callback.load()) std::this_thread::yield();
}
}

NXTEST(guest_worker_sleeps_and_yields_without_clobbering_void_svc_registers) {
    Environment environment;
    REQUIRE(environment.ready);
    nxrt::fn_register(0x100000, sleep_worker);
    const auto stack = nxrt::mem::alloc_kernel(0x4000);
    REQUIRE(stack);
    k::ThreadParams params;
    params.entry = 0x100000;
    params.stack_top = stack + 0x4000;
    params.name = "sleep-worker";
    const auto handle = k::thread_create(params);
    REQUIRE(handle);
    REQUIRE(k::thread_start(handle) == k::kOk);
    REQUIRE(k::thread_join(handle, 5000));
    CHECK(worker_registers);
    CHECK(worker_durations);
    CHECK_EQ(nxrt::svc_call_count(0x0B), 5u);
    CHECK_EQ(nxrt::svc_unknown_total(), 0u);
}

NXTEST(expired_sleep_cannot_return_to_guest_before_resume) {
    Environment environment;
    REQUIRE(environment.ready);
    CHECK(life::snapshot().phase == life::Phase::Running);
    std::atomic<bool> returned{false};
    std::thread worker([&] {
        if (!k::main_thread_adopt(0x100000, "sleep-suspend")) return;
        auto* c = k::current_ctx();
        c->x[0] = 100 * kMs;
        nxrt::svc_dispatch(c, 0x0B);
        returned = c->x[0] == 100 * kMs;
        k::main_thread_release();
    });
    const bool waiting = until([] { return life::snapshot().waiting == 1; });
    const auto generation = life::set_suspended(true);
    const bool acknowledged = life::wait_suspended(generation, 5000);
    const bool parked = until([] { return life::snapshot().parked == 1; });
    const bool withheld = !returned.load();
    life::set_suspended(false);
    worker.join();
    CHECK(waiting && acknowledged && parked && withheld && returned.load());
    CHECK(life::snapshot().phase == life::Phase::Running);
    CHECK_EQ(life::snapshot().participants, size_t{0});
}

NXTEST(blocked_hooks_drain_before_suspend_and_resume_before_running_again) {
    Environment environment;
    REQUIRE(environment.ready);
    hook_entered = release_hook = hook_active = false;
    hook_calls = 0;
    std::atomic<bool> returned{false};
    std::thread worker([&] {
        if (!k::main_thread_adopt(0x100000, "sleep-hook")) return;
        k::set_blocked_hook(k::current_thread()->host_tid, blocked_hook);
        auto* c = k::current_ctx();
        c->x[0] = 200 * kMs;
        nxrt::svc_dispatch(c, 0x0B);
        returned = c->x[0] == 200 * kMs;
        k::set_blocked_hook(0, nullptr);
        k::main_thread_release();
    });
    const bool entered = until([] { return hook_entered.load(); });
    const auto generation = life::set_suspended(true);
    const bool pending = !life::wait_suspended(generation, 10);
    release_hook = true;
    const bool acknowledged = life::wait_suspended(generation, 5000);
    const bool parked = until([] { return life::snapshot().parked == 1; });
    const bool withheld = !returned.load() && hook_calls.load() == 1;
    life::set_suspended(false);
    worker.join();
    CHECK(entered && hook_active.load() && pending && acknowledged && parked && withheld && returned.load());
    CHECK_EQ(life::snapshot().participants, size_t{0});
}

NXTEST(sleep_nested_in_protected_callback_is_not_a_quiescent_outer_svc) {
    Environment environment;
    REQUIRE(environment.ready);
    nested_entered = nested_returned = release_callback = false;
    const auto thunk = nxrt::hle_register("sleep-protected", protected_sleeper);
    std::atomic<bool> returned{false};
    std::thread worker([&] {
        if (!k::main_thread_adopt(0x100000, "sleep-protected")) return;
        nxrt::dispatch_call(k::current_ctx(), thunk);
        returned = true;
        k::main_thread_release();
    });
    const bool entered = until([] { return nested_entered.load(); });
    const auto generation = life::set_suspended(true);
    const bool drained_sleep = until([] { return nested_returned.load(); });
    const bool pending = !life::wait_suspended(generation, 10);
    release_callback = true;
    const bool acknowledged = life::wait_suspended(generation, 5000);
    const bool withheld = !returned.load();
    life::set_suspended(false);
    worker.join();
    CHECK(entered && drained_sleep && pending && acknowledged && withheld && returned.load());
    CHECK_EQ(life::snapshot().participants, size_t{0});
}
