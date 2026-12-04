// SPDX-License-Identifier: GPL-3.0-or-later
// Kernel-level synchronisation with the semantics of the Horizon SVCs: ArbitrateLock/Unlock (guest mutex words),
// WaitProcessWideKeyAtomic/SignalProcessWideKey (condition variables), WaitForAddress/SignalToAddress, WaitSynchronization and
// CancelSynchronization. The recompiled SDK's nn::os mutexes and condition variables sit on these.
// Logic ported from SuperMarioWonderRecomp runtime/src/kernel.cpp (MIT, Copyright (c) 2026 BelmanteGu; see THIRD_PARTY_NOTICES.md),
// reworked: one host kernel lock, a condition variable per thread, waiters woken in priority order, a pending
// CancelSynchronization is remembered until the next wait.
#include <algorithm>
#include <chrono>
#include <cstdio>
#include <functional>
#include <limits>
#include <new>
#include <string>
#include <atomic>
#include <vector>

#include "kernel_internal.h"
#include "nxrt/config.h"
#include "nxrt/gauge.h"
#include "nxrt/kernel.h"
#include "nxrt/lifecycle.h"
#include "nxrt/log.h"
#ifndef _WIN32
#include "nxrt/memory.h"
#endif

namespace nxrt::kernel {
namespace detail {

HostLock g_k;

namespace {
std::vector<KThread*> g_sync_waiters;    // in WaitSynchronization: woken by any change of waitable state
std::vector<KThread*> g_mutex_waiters;   // waiting for a guest mutex word to be handed over
std::vector<KThread*> g_cv_waiters;      // waiting on a process-wide key
std::vector<KThread*> g_addr_waiters;    // WaitForAddress

struct Guard {
    Guard() { g_k.lock(); }
    ~Guard() { g_k.unlock(); }
};

void remove_from(std::vector<KThread*>& v, KThread* t) { v.erase(std::remove(v.begin(), v.end(), t), v.end()); }

uint32_t load32(uint64_t a) { return __atomic_load_n(reinterpret_cast<uint32_t*>(a), __ATOMIC_SEQ_CST); }
void store32(uint64_t a, uint32_t v) { __atomic_store_n(reinterpret_cast<uint32_t*>(a), v, __ATOMIC_SEQ_CST); }
bool cas32(uint64_t a, uint32_t expected, uint32_t v) {
    return __atomic_compare_exchange_n(reinterpret_cast<uint32_t*>(a), &expected, v, false, __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST);
}

// The calling guest thread, or a per-host-thread stand-in (tests and host threads that call kernel functions directly).
KThread& self() {
    if (KThread* t = current_thread()) return *t;
    static thread_local KThread host;
    return host;
}

// Highest priority (lowest number) first, FIFO among equals: the order in which Horizon hands a mutex over or signals a key.
KThread* pick_best(std::vector<KThread*>& v, uint64_t KThread::*field, uint64_t value) {
    KThread* best = nullptr;
    for (KThread* t : v)
        if (t->*field == value && (!best || t->prio < best->prio)) best = t;
    return best;
}

// Hands the mutex word at addr to its best waiter (or clears it). g_k held.
void unlock_mutex(uint64_t addr) {
    KThread* next = pick_best(g_mutex_waiters, &KThread::wait_mutex, addr);
    if (!next) {
        store32(addr, 0);
        return;
    }
    int more = 0;
    for (KThread* t : g_mutex_waiters)
        if (t != next && t->wait_mutex == addr) more++;
    remove_from(g_mutex_waiters, next);
    store32(addr, next->wait_tag | (more ? kHandleWaitMask : 0));
    wake_thread(*next);
}

// Monotonic nanoseconds from the registered console's tick frequency, split so the multiplication cannot overflow.
int64_t now_ns() {
#ifdef _WIN32
    const uint64_t t = system_tick();
    const uint64_t hz = tick_hz();
    return static_cast<int64_t>((t / hz) * 1000000000ull + (t % hz) * 1000000000ull / hz);
#else
    return std::chrono::duration_cast<std::chrono::nanoseconds>(
        std::chrono::steady_clock::now().time_since_epoch()).count();
#endif
}

// Horizon saturates deadlines which exceed its signed timer range.
int64_t wait_deadline(int64_t timeout_ns) {
    if (timeout_ns <= 0) return 0;
    const int64_t now = now_ns();
    return now > std::numeric_limits<int64_t>::max() - timeout_ns
        ? std::numeric_limits<int64_t>::max() : now + timeout_ns;
}

uint32_t wait_milliseconds(int64_t remaining_ns) {
    const int64_t ms = remaining_ns / 1000000 + (remaining_ns % 1000000 != 0);
    return static_cast<uint32_t>(std::min<int64_t>(ms, 0x7FFFFFFE));
}

// set_blocked_hook: the host thread that runs a hook while it is blocked in a kernel wait, and the hook.
std::atomic<uint32_t> g_blocked_tid{0};
std::atomic<void (*)()> g_blocked_fn{nullptr};

bool wait_cv(KThread& t, uint32_t ms) {
#ifdef _WIN32
    return SleepConditionVariableSRW(thread_cv(t), &g_k.native, ms, 0) != 0;
#else
    const uint64_t generation = t.host_wake_generation.load(std::memory_order_acquire);
    g_k.unlock();
    const bool quiescent = lifecycle::begin_quiescent_wait();
    bool woke;
    {
        std::unique_lock lock(t.host_wait_mutex);
        const auto notified = [&] { return t.host_wake_generation.load(std::memory_order_acquire) != generation; };
        if (ms == UINT32_MAX) { t.host_cv.wait(lock, notified); woke = true; }
        else woke = t.host_cv.wait_for(lock, std::chrono::milliseconds(ms), notified);
    }
    if (quiescent) lifecycle::end_quiescent_wait();
    g_k.lock();
    return woke;
#endif
}

}  // namespace

// One sleep on t's condition variable (g_k held, released while sleeping). On the thread set_blocked_hook names it sleeps 10 ms at most and,
// when that runs out, calls the hook with g_k released. Every caller loops and re-checks its condition, so a wake that comes while the hook
// runs is not lost.
void sleep_locked(KThread& t, uint32_t ms) {
    void (*fn)() = g_blocked_fn.load(std::memory_order_acquire);
    if (fn && host_thread_id() == g_blocked_tid.load(std::memory_order_relaxed)) {
        if (!wait_cv(t, std::min<uint32_t>(ms, 10))) {
            g_k.unlock();
            fn();
            g_k.lock();
        }
        return;
    }
    wait_cv(t, ms);
}

// Waits (g_k held, released while sleeping) until t.wake or the timeout; false on timeout.
bool block_until_wake(KThread& t, int64_t until) {
    while (!t.wake) {
        uint32_t ms = UINT32_MAX;
        if (until >= 0) {
            int64_t rem = until - now_ns();
            if (rem <= 0) return false;
            ms = wait_milliseconds(rem);
        }
        sleep_locked(t, ms);
    }
    return true;
}

bool block_on_wake(KThread& t, int64_t timeout_ns) {
    return block_until_wake(t, timeout_ns < 0 ? timeout_ns : wait_deadline(timeout_ns));
}

void wake_thread(KThread& t, uint32_t result) {
    t.wake = true;
    t.wait_result = result;
    wake_cv(t);
}

void thread_mark_exited(KThread& t) {
    Guard g;
    t.exited = true;
#ifndef _WIN32
    mutex_thread_exited_locked(t);
#endif
    for (KThread* w : g_sync_waiters) wake_cv(*w);
}

void sync_reset() {
    Guard g;
#ifndef _WIN32
    mutex_reset_locked();
#endif
    g_sync_waiters.clear();
    g_mutex_waiters.clear();
    g_cv_waiters.clear();
    g_addr_waiters.clear();
}

}  // namespace detail

using namespace detail;

std::string sync_wait_report() {
    // Called from the watchdog thread while the process may be frozen: never block on the kernel lock.
    if (!g_k.try_lock()) return "kernel sync report: the kernel lock is held (a thread is inside a sync call)\n";
    struct Release { ~Release() { g_k.unlock(); } } release;
    std::string out = "kernel sync waiters:\n";
    char b[256];
    auto list = [&](const char* kind, const std::vector<KThread*>& v, uint64_t KThread::*field) {
        for (KThread* t : v) {
            const uint64_t a = t->*field;
            // A waiter does not retain a memory borrow. Diagnostics must not dereference
            // its address: the mapping may have disappeared while the thread slept.
            std::snprintf(b, sizeof b, "  %-18s %s (guest %llu) address 0x%llx tag 0x%x wake %d\n", kind, t->name.c_str(),
                          static_cast<unsigned long long>(t->id), static_cast<unsigned long long>(a), t->wait_tag, t->wake ? 1 : 0);
            out += b;
        }
    };
    list("WaitForAddress", g_addr_waiters, &KThread::wait_addr);
    list("process-wide key", g_cv_waiters, &KThread::wait_key);
    list("mutex hand-over", g_mutex_waiters, &KThread::wait_mutex);
#ifndef _WIN32
    mutex_report_locked(out);
#endif
    std::snprintf(b, sizeof b, "  WaitSynchronization waiters: %zu\n", g_sync_waiters.size());
    out += b;
    return out;
}

uint32_t arbitrate_lock(uint32_t owner, uint64_t addr, uint32_t tag) {
    if (addr & 3) return kInvalidAddress;
    Guard g;
    KThread& me = self();
    if (load32(addr) != (owner | kHandleWaitMask)) return kOk;      // the owner already released it: the caller retries in guest code
    me.wake = false;
    me.wait_mutex = addr;
    me.wait_tag = tag;
    g_mutex_waiters.push_back(&me);
    block_on_wake(me, -1);
    return me.wait_result;
}

uint32_t arbitrate_unlock(uint64_t addr) {
    if (addr & 3) return kInvalidAddress;
    Guard g;
    unlock_mutex(addr);
    return kOk;
}

uint32_t wait_process_wide_key(uint64_t mutex, uint64_t key, uint32_t tag, int64_t timeout_ns) {
#ifndef _WIN32
    // The Horizon ABI aligns the key down; only the mutex must be aligned.
    key &= ~uint64_t{3};
#endif
    if (mutex & 3 || key & 3) return kInvalidAddress;
    Guard g;
    KThread& me = self();
    // Like Horizon: the condition variable's "has waiters" word is written BEFORE the mutex is released. The SDK's Signal/Broadcast
    // read that word in guest code and skip the SVC when it is 0; the other order lost wake-ups (Wonder: a thread took the freed mutex,
    // posted, saw 0, and the waiter then slept forever).
    me.wake = false;
    me.wait_mutex = mutex;
    me.wait_key = key;
    me.wait_tag = tag;
    me.wait_result = 0;
    g_cv_waiters.push_back(&me);
    store32(key, 1);
    unlock_mutex(mutex);
    if (timeout_ns == 0 || !block_on_wake(me, timeout_ns)) {
        // Timed out (not handed the mutex): leave the condition variable or the mutex queue a signal moved us to, return without
        // the mutex (the SDK re-locks it itself: TimedWait -> InternalCriticalSection::Enter).
        remove_from(g_cv_waiters, &me);
        remove_from(g_mutex_waiters, &me);
        bool others = std::any_of(g_cv_waiters.begin(), g_cv_waiters.end(), [&](KThread* t) { return t->wait_key == key; });
        if (!others) store32(key, 0);
        return kTimedOut;
    }
    return me.wait_result;
}

uint32_t signal_process_wide_key(uint64_t key, int32_t count) {
#ifndef _WIN32
    key &= ~uint64_t{3};
#endif
    if (key & 3) return kInvalidAddress;
    Guard g;
    int n = 0;
    while (count <= 0 || n < count) {
        KThread* t = pick_best(g_cv_waiters, &KThread::wait_key, key);
        if (!t) break;
        remove_from(g_cv_waiters, t);
        n++;
        // Try to give it the mutex right away.
        for (;;) {
            uint32_t v = load32(t->wait_mutex);
            if (v == 0) {
                if (!cas32(t->wait_mutex, 0, t->wait_tag)) continue;
                wake_thread(*t);
                break;
            }
            if (!(v & kHandleWaitMask) && !cas32(t->wait_mutex, v, v | kHandleWaitMask)) continue;
            g_mutex_waiters.push_back(t);
            break;
        }
    }
    bool others = std::any_of(g_cv_waiters.begin(), g_cv_waiters.end(), [&](KThread* t) { return t->wait_key == key; });
    if (!others) store32(key, 0);
    return kOk;
}

uint32_t wait_for_address(uint64_t addr, uint32_t type, int32_t value, int64_t timeout_ns) {
    if (addr & 3) return kInvalidAddress;
    if (type > 2) return kInvalidEnum;
    Guard g;
    KThread& me = self();
    int32_t cur = static_cast<int32_t>(load32(addr));
    switch (type) {
        case 0:  // WaitIfLessThan
            if (!(cur < value)) return kInvalidState;
            break;
        case 1:  // DecrementAndWaitIfLessThan: one atomic step, as the kernel's exclusive load/store loop (guest threads change the word
                 // with their own atomics without the kernel lock; a plain load and store lost their updates)
            for (;;) {
                if (!(cur < value)) return kInvalidState;
                if (cas32(addr, static_cast<uint32_t>(cur), static_cast<uint32_t>(cur) - 1u)) break;
                cur = static_cast<int32_t>(load32(addr));
            }
            break;
        case 2:  // WaitIfEqual
            if (cur != value) return kInvalidState;
            break;
    }
    if (timeout_ns == 0) return kTimedOut;
    me.wake = false;
    me.wait_addr = addr;
    me.wait_result = 0;
    g_addr_waiters.push_back(&me);
    if (!block_on_wake(me, timeout_ns)) {
        remove_from(g_addr_waiters, &me);
        return kTimedOut;
    }
    return me.wait_result;
}

uint32_t signal_to_address(uint64_t addr, uint32_t type, int32_t value, int32_t count) {
    if (addr & 3) return kInvalidAddress;
    if (type > 2) return kInvalidEnum;
    Guard g;
    int waiters = static_cast<int>(std::count_if(g_addr_waiters.begin(), g_addr_waiters.end(), [&](KThread* t) { return t->wait_addr == addr; }));
    switch (type) {
        case 0:  // Signal
            break;
        case 1:  // SignalAndIncrementIfEqual
            if (!cas32(addr, static_cast<uint32_t>(value), static_cast<uint32_t>(value) + 1u)) return kInvalidState;
            break;
        case 2: {  // SignalAndModifyByWaitingCountIfEqual
            // The guest operation is a 32-bit atomic update, including wraparound.
            uint32_t updated;
            if (count <= 0)
                updated = waiters ? static_cast<uint32_t>(value) - 1u : static_cast<uint32_t>(value) + 1u;
            else if (waiters)
                updated = waiters <= count ? static_cast<uint32_t>(value) - 1u : static_cast<uint32_t>(value);
            else
                updated = static_cast<uint32_t>(value) + 1u;
            if (!cas32(addr, static_cast<uint32_t>(value), updated)) return kInvalidState;
            break;
        }
    }
    int n = 0;
    while (count <= 0 || n < count) {
        KThread* t = pick_best(g_addr_waiters, &KThread::wait_addr, addr);
        if (!t) break;
        remove_from(g_addr_waiters, t);
        wake_thread(*t);
        n++;
    }
    return kOk;
}

#ifndef _WIN32
namespace detail {
namespace {
uint32_t address_refused(const char* operation, uint32_t result, const char* reason) {
    NXLOG_W("kernel", "%s: %s", operation, reason);
    return result;
}

uint32_t check_user_address(const char* operation, uint64_t address, uint32_t type) {
    if (address >= mem::kGuestVaEnd)
        return address_refused(operation, kInvalidMemoryState, "address outside the guest user range");
    if (address & 3)
        return address_refused(operation, kInvalidAddress, "unaligned arbitration word");
    if (type > 2)
        return address_refused(operation, kInvalidEnum, "unknown arbitration type");
    return kOk;
}
}

uint32_t wait_for_address_user(uint64_t addr, uint32_t type, int32_t value, int64_t timeout_ns) {
    if (const auto result = check_user_address("WaitForAddress", addr, type)) return result;
    auto* current = current_thread();
    auto me = current ? current->self.lock() : nullptr;
    if (!me) return address_refused("WaitForAddress", kInvalidState, "no current guest thread");
    std::lock_guard lock(g_k);
    if (timeout_ns) {
        try {
            g_addr_waiters.reserve(g_addr_waiters.size() + 1);
        } catch (const std::bad_alloc&) {
            return address_refused("WaitForAddress", kOutOfMemory, "waiter allocation failed");
        }
    }
    uint32_t word = 0;
    if (!mem::atomic_load_u32(addr, word))
        return address_refused("WaitForAddress", kInvalidMemoryState, "arbitration word is not readable");
    for (;;) {
        const int32_t cur = static_cast<int32_t>(word);
        if (type == 2 ? cur != value : cur >= value) return kInvalidState;
        if (type != 1) break;
        const auto result = mem::atomic_compare_exchange_u32(addr, word, word - 1u);
        if (result == mem::AtomicCompareExchange::Inaccessible)
            return address_refused("WaitForAddress", kInvalidMemoryState, "arbitration word is not writable");
        if (result == mem::AtomicCompareExchange::Exchanged) break;
    }
    if (!timeout_ns) return kTimedOut;
    me->wake = false;
    me->wait_addr = addr;
    me->wait_result = kOk;
    g_addr_waiters.push_back(me.get());
    // Retain the actual guest thread above the lock, not a handle lookup or a
    // borrowed guest word. g_k serializes predicate/enqueue against signaling.
    struct Registration {
        KThread* thread;
        ~Registration() {
            remove_from(g_addr_waiters, thread);
            thread->wait_addr = 0;
        }
    } registration{me.get()};
    if (!block_on_wake(*me, timeout_ns)) return kTimedOut;
    return me->wait_result;
}

uint32_t signal_to_address_user(uint64_t addr, uint32_t type, int32_t value, int32_t count) {
    if (const auto result = check_user_address("SignalToAddress", addr, type)) return result;
    std::lock_guard lock(g_k);
    if (type) {
        uint32_t expected = static_cast<uint32_t>(value), updated = expected + 1u;
        if (type == 2) {
            const auto waiting = static_cast<size_t>(std::count_if(g_addr_waiters.begin(), g_addr_waiters.end(),
                [&](const KThread* thread) { return thread->wait_addr == addr; }));
            if (waiting)
                updated = count <= 0 || waiting <= static_cast<size_t>(count) ? expected - 1u : expected;
        }
        const auto result = mem::atomic_compare_exchange_u32(addr, expected, updated);
        if (result == mem::AtomicCompareExchange::Inaccessible)
            return address_refused("SignalToAddress", kInvalidMemoryState, "arbitration word is not writable");
        if (result == mem::AtomicCompareExchange::Different) return kInvalidState;
    }
    // Plain Signal uses an address token, not its contents, even if the mapping
    // disappeared while waiting. Modifying variants recheck access before waking.
    for (int64_t n = 0; count <= 0 || n < count; ++n) {
        auto* thread = pick_best(g_addr_waiters, &KThread::wait_addr, addr);
        if (!thread) break;
        remove_from(g_addr_waiters, thread);
        wake_thread(*thread);
    }
    return kOk;
}
}
#endif

uint32_t wait_synchronization(const uint32_t* handles, int32_t count, int64_t timeout_ns, int32_t* index_out) {
    if (count < 0 || count > 0x40) return kOutOfRange;
    std::vector<std::shared_ptr<KObject>> objs;
    for (int i = 0; i < count; i++) {
        auto o = handle_get(handles[i]);
        if (!o) {
            if (index_out) *index_out = -1;
            return kInvalidHandle;
        }
        objs.push_back(std::move(o));
    }
    auto ready = [&]() -> int {
        for (int i = 0; i < count; i++)
            if (objs[i]->signaled()) return i;
        return -1;
    };
    const int64_t until = wait_deadline(timeout_ns);
    Guard g;
    KThread& me = self();
    g_sync_waiters.push_back(&me);
    struct Leave {
        KThread* t;
        ~Leave() { remove_from(g_sync_waiters, t); }
    } leave{&me};
    for (;;) {
        if (me.cancel_sync) {
            me.cancel_sync = false;
            return kCancelled;
        }
        int i = ready();
        if (i >= 0) {
            if (index_out) *index_out = i;
            objs[i]->consume();
            return kOk;
        }
        if (timeout_ns == 0) return kTimedOut;
        uint32_t ms = UINT32_MAX;
        if (timeout_ns > 0) {
            int64_t rem = until - now_ns();
            if (rem <= 0) return kTimedOut;
            ms = wait_milliseconds(rem);
        }
        sleep_locked(me, ms);
    }
}

namespace detail {
void (*blocked_hook_here())() {
    void (*fn)() = g_blocked_fn.load(std::memory_order_acquire);
    return fn && host_thread_id() == g_blocked_tid.load(std::memory_order_relaxed) ? fn : nullptr;
}
}  // namespace detail

void set_blocked_hook(uint32_t host_tid, void (*fn)()) {
    g_blocked_tid.store(host_tid, std::memory_order_relaxed);
    g_blocked_fn.store(fn, std::memory_order_release);
}

uint32_t cancel_synchronization(uint32_t thread_handle) {
    auto t = handle_as<KThread>(thread_handle);
    if (!t) return kInvalidHandle;
    Guard g;
    t->cancel_sync = true;
    if (std::find(g_sync_waiters.begin(), g_sync_waiters.end(), t.get()) != g_sync_waiters.end()) wake_cv(*t);
    return kOk;
}

void notify_waitable_changed() {
    Guard g;
    for (KThread* t : g_sync_waiters) wake_cv(*t);
}

// ---- gauges (include/nxrt/gauge.h): wait-queue lengths ----
namespace {
// Removes its gauge when the file's statics are torn down (declared after the wait queues, so it goes first).
struct GaugeHook {
    const char* name;
    GaugeHook(const char* n, std::function<int64_t()> f) : name(n) { nxrt::gauge_register(n, std::move(f)); }
    ~GaugeHook() { nxrt::gauge_unregister(name); }
};

// Length of one wait queue under the kernel lock. The sampler never waits for the kernel lock: -1 while a thread holds it.
int64_t queue_len(const std::vector<KThread*>& v) {
    if (!g_k.try_lock()) return -1;
    const int64_t n = static_cast<int64_t>(v.size());
    g_k.unlock();
    return n;
}

GaugeHook gauge_wait_sync("kernel.waiters_sync", [] { return queue_len(g_sync_waiters); });
GaugeHook gauge_wait_mutex("kernel.waiters_mutex", [] { return queue_len(g_mutex_waiters); });
GaugeHook gauge_wait_cv("kernel.waiters_cv", [] { return queue_len(g_cv_waiters); });
GaugeHook gauge_wait_addr("kernel.waiters_addr", [] { return queue_len(g_addr_waiters); });
}  // namespace

}  // namespace nxrt::kernel
