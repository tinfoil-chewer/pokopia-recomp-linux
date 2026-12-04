// SPDX-License-Identifier: GPL-3.0-or-later
#include <atomic>
#include <barrier>
#include <chrono>
#include <cstdlib>
#include <limits>
#include <thread>
#include <vector>
#ifndef _WIN32
#include <unistd.h>
#endif

#include "nxrt/dispatch.h"
#include "nxrt/kernel.h"
#include "nxrt/lifecycle.h"
#include "nxrt/memory.h"
#include "nxrt/svc.h"
#include "test_framework.h"

NXTEST_GROUP(svc_sync)

namespace k = nxrt::kernel;

namespace {
uint32_t call(uint32_t number, uint32_t handle) {
    ::Ctx c{};
    c.x[0] = 0xabcdef0000000000ull | handle;
    nxrt::svc_dispatch(&c, number);
    return static_cast<uint32_t>(c.x[0]);
}

struct Scope {
    bool had_memory = nxrt::mem::initialised();
    Scope() {
        k::kernel_reset();
        nxrt::svc_init();
        nxrt::svc_register_sync_group();
        nxrt::svc_register_thread_core_group();
    }
    ~Scope() {
#ifndef _WIN32
        nxrt::lifecycle::set_suspended(false);
#endif
        k::kernel_reset();
        nxrt::fn_clear();
        if (!had_memory) nxrt::mem::shutdown();
    }
};

struct Pair {
    uint32_t write = 0, read = 0;
    bool create() {
        ::Ctx c{};
        nxrt::svc_dispatch(&c, 0x45);
        write = static_cast<uint32_t>(c.x[1]);
        read = static_cast<uint32_t>(c.x[2]);
        return c.x[0] == k::kOk && write && read;
    }
};

template <class F>
bool wait_until(F predicate) {
    const auto limit = std::chrono::steady_clock::now() + std::chrono::seconds(5);
    while (!predicate()) {
        if (std::chrono::steady_clock::now() >= limit) return false;
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    return true;
}

struct Wait {
    uint64_t list = 0;
    int64_t timeout = 2000000000;
    uint64_t result = ~uint64_t{0}, index = ~uint64_t{0};
    uint64_t retry_result = ~uint64_t{0};
    std::atomic<bool> returned{false};
};

void waiter(::Ctx* c) {
    auto& w = *reinterpret_cast<Wait*>(c->x[0]);
    c->x[1] = w.list;
    c->x[2] = 1;
    c->x[3] = static_cast<uint64_t>(w.timeout);
    nxrt::svc_dispatch(c, 0x18);
    w.result = c->x[0];
    w.index = c->x[1];
    if (w.result == k::kCancelled) {
        c->x[1] = w.list;
        c->x[2] = 1;
        c->x[3] = 0;
        nxrt::svc_dispatch(c, 0x18);
        w.retry_result = c->x[0];
    }
    w.returned = true;
}

uint32_t create_waiter(Wait& wait) {
    constexpr uint64_t entry = 0x100000;
    nxrt::fn_register(entry, waiter);
    k::ThreadParams p;
    p.entry = entry;
    p.arg = reinterpret_cast<uint64_t>(&wait);
    p.stack_top = nxrt::mem::alloc_kernel(0x4000) + 0x4000;
    return k::thread_create(p);
}

void join(uint32_t handle) {
    // Same bounded guest-thread join rule as test_kernel_threads.cpp.
    if (!k::thread_join(handle, 5000)) {
        std::fprintf(stderr, "svc_sync guest waiter exceeded its deadline\n");
        std::_Exit(3);
    }
}

bool waiting() {
    return k::sync_wait_report().find("WaitSynchronization waiters: 1\n") != std::string::npos;
}

#ifndef _WIN32
uint32_t address_wait(uint64_t word, uint32_t type, int32_t value, int64_t timeout) {
    ::Ctx c{};
    c.x[0] = word;
    c.x[1] = 0xabcdef0000000000ull | type;
    c.x[2] = 0xabcdef0000000000ull | static_cast<uint32_t>(value);
    c.x[3] = static_cast<uint64_t>(timeout);
    nxrt::svc_dispatch(&c, 0x34);
    return static_cast<uint32_t>(c.x[0]);
}

uint32_t address_signal(uint64_t word, uint32_t type, int32_t value, int32_t count) {
    ::Ctx c{};
    c.x[0] = word;
    c.x[1] = 0xabcdef0000000000ull | type;
    c.x[2] = 0xabcdef0000000000ull | static_cast<uint32_t>(value);
    c.x[3] = 0xabcdef0000000000ull | static_cast<uint32_t>(count);
    nxrt::svc_dispatch(&c, 0x35);
    return static_cast<uint32_t>(c.x[0]);
}

struct AddressWait {
    uint64_t word = 0;
    int32_t value = 0;
    int64_t timeout = -1;
    uint32_t result = ~0u;
    std::atomic<bool> returned{false};
};

void word_waiter(::Ctx* c) {
    auto& w = *reinterpret_cast<AddressWait*>(c->x[0]);
    w.result = address_wait(w.word, 2, w.value, w.timeout);
    w.returned = true;
}

uint32_t start_word_waiter(AddressWait& wait, int priority = 44) {
    constexpr uint64_t entry = 0x100100;
    nxrt::fn_register(entry, word_waiter);
    k::ThreadParams p;
    p.entry = entry;
    p.arg = reinterpret_cast<uint64_t>(&wait);
    p.stack_top = nxrt::mem::alloc_kernel(0x4000) + 0x4000;
    p.prio = priority;
    const uint32_t handle = k::thread_create(p);
    if (!handle || k::thread_start(handle) != k::kOk) std::_Exit(3);
    return handle;
}

bool queued(const char* kind, size_t count = 1) {
    const auto report = k::sync_wait_report();
    size_t found = 0, pos = 0;
    while ((pos = report.find(kind, pos)) != std::string::npos) { ++found; ++pos; }
    return found == count;
}

struct GuestMain {
    uint32_t handle = k::main_thread_adopt(0x8000, "mutex-main");
    ~GuestMain() { k::main_thread_release(); }
};

uint32_t mutex_lock(uint32_t owner, uint64_t word, uint32_t tag) {
    ::Ctx c{};
    c.x[0] = 0xabcdef0000000000ull | owner;
    c.x[1] = word;
    c.x[2] = 0xabcdef0000000000ull | tag;
    nxrt::svc_dispatch(&c, 0x1A);
    return static_cast<uint32_t>(c.x[0]);
}

uint32_t mutex_unlock(uint64_t word) {
    ::Ctx c{};
    c.x[0] = word;
    nxrt::svc_dispatch(&c, 0x1B);
    return static_cast<uint32_t>(c.x[0]);
}

uint32_t process_wait(uint64_t word, uint64_t key, uint32_t tag, int64_t timeout) {
    ::Ctx c{};
    c.x[0] = word;
    c.x[1] = key;
    c.x[2] = tag;
    c.x[3] = static_cast<uint64_t>(timeout);
    nxrt::svc_dispatch(&c, 0x1C);
    return static_cast<uint32_t>(c.x[0]);
}

void process_signal(uint64_t key, int32_t count) {
    ::Ctx c{};
    c.x[0] = key;
    c.x[1] = static_cast<uint32_t>(count);
    nxrt::svc_dispatch(&c, 0x1D);
}

int priority(uint32_t handle) {
    ::Ctx c{};
    c.x[1] = handle;
    nxrt::svc_dispatch(&c, 0x0C);
    CHECK_EQ(c.x[0], uint64_t{k::kOk});
    return static_cast<int>(c.x[1]);
}

struct MutexWait {
    uint64_t word = 0, key = 0;
    uint32_t owner = 0, tag = 0;
    bool unlock_only = false, condition = false;
    int64_t timeout = -1;
    uint32_t result = ~0u, unlock_result = ~0u, observed_word = 0;
    std::atomic<bool> entered{false}, release{false}, returned{false};
};

void mutex_waiter(::Ctx* c) {
    auto& w = *reinterpret_cast<MutexWait*>(c->x[0]);
    if (w.unlock_only) {
        w.result = mutex_unlock(w.word);
    } else {
        w.result = w.condition ? process_wait(w.word, w.key, w.tag, w.timeout) :
                                mutex_lock(w.owner, w.word, w.tag);
        if (w.result == k::kOk) {
            nxrt::mem::atomic_load_u32(w.word, w.observed_word);
            w.entered = true;
            const bool quiet = nxrt::lifecycle::begin_quiescent_wait();
            const bool released = wait_until([&] { return w.release.load(); });
            if (quiet) nxrt::lifecycle::end_quiescent_wait();
            w.unlock_result = released ? mutex_unlock(w.word) : k::kTimedOut;
        }
    }
    w.returned = true;
}

uint32_t start_mutex_waiter(MutexWait& wait, int prio = 44) {
    constexpr uint64_t entry = 0x100200;
    nxrt::fn_register(entry, mutex_waiter);
    k::ThreadParams p;
    p.entry = entry;
    p.arg = reinterpret_cast<uint64_t>(&wait);
    p.stack_top = nxrt::mem::alloc_kernel(0x4000) + 0x4000;
    p.prio = prio;
    const uint32_t handle = k::thread_create(p);
    if (!wait.tag) wait.tag = handle;
    if (wait.condition && !nxrt::mem::atomic_store_u32(wait.word, handle)) std::_Exit(3);
    if (!handle || k::thread_start(handle) != k::kOk) std::_Exit(3);
    return handle;
}
#endif
}

#ifndef _WIN32
NXTEST(guest_buffer_copy_checks_the_full_read_range_without_partial_output) {
    Scope scope;
    namespace memory = nxrt::mem;
    const uint64_t page = static_cast<uint64_t>(sysconf(_SC_PAGESIZE));
    const uint64_t address = memory::alloc_kernel(2 * page);
    REQUIRE(address != 0);
    const uint64_t crossing = address + page - 4;
    constexpr uint64_t expected = 0x123456789abcdef0ull;
    REQUIRE(memory::copy_to_guest(crossing, &expected, sizeof(expected)));
    REQUIRE(memory::protect(address + page, page, memory::Prot::R));
    uint64_t copied = 0;
    REQUIRE(memory::copy_from_guest(crossing, &copied, sizeof(copied)));
    CHECK_EQ(copied, expected);
    REQUIRE(memory::protect(address + page, page, memory::Prot::None));
    copied = 42;
    CHECK(!memory::copy_from_guest(crossing, &copied, sizeof(copied)));
    CHECK_EQ(copied, 42ull);
    REQUIRE(memory::decommit(address + page, page));
    CHECK(!memory::copy_from_guest(crossing, &copied, sizeof(copied)));
    CHECK_EQ(copied, 42ull);
    CHECK(!memory::copy_from_guest(std::numeric_limits<uint64_t>::max() - 3, &copied, sizeof(copied)));
    CHECK_EQ(copied, 42ull);
    CHECK(!memory::copy_from_guest(address, nullptr, 1));
}

NXTEST(guest_word_atomics_use_owned_page_permissions_not_query_metadata) {
    Scope scope;
    namespace memory = nxrt::mem;
    const uint64_t page = static_cast<uint64_t>(sysconf(_SC_PAGESIZE));
    const uint64_t word = memory::alloc_kernel(page);
    REQUIRE(word != 0);
    const auto prior = memory::vm_query(word);
    REQUIRE(memory::atomic_store_u32(word, 0x12345678));
    uint32_t value = 0;
    REQUIRE(memory::atomic_load_u32(word, value));
    CHECK_EQ(value, 0x12345678u);
    uint32_t expected = 0;
    CHECK(memory::atomic_compare_exchange_u32(word, expected, 7) == memory::AtomicCompareExchange::Different);
    CHECK_EQ(expected, 0x12345678u);
    CHECK(memory::atomic_compare_exchange_u32(word, expected, 7) == memory::AtomicCompareExchange::Exchanged);
    REQUIRE(memory::atomic_load_u32(word, value));
    CHECK_EQ(value, 7u);
    REQUIRE(memory::atomic_store_u32(word, 0x12345678));
    value = 0xabcdef01;
    CHECK(!memory::atomic_load_u32(word + 1, value));
    CHECK_EQ(value, 0xabcdef01u);
    CHECK(!memory::atomic_store_u32(word + 1, 0));
    memory::vm_set(word, page, memory::kMemHeap, 3);
    REQUIRE(memory::protect(word, page, memory::Prot::R));
    CHECK(memory::atomic_compare_exchange_u32(word, expected, 7) == memory::AtomicCompareExchange::Inaccessible);
    CHECK_EQ(expected, 0x12345678u);
    CHECK(!memory::atomic_store_u32(word, 0));
    REQUIRE(memory::atomic_load_u32(word, value));
    CHECK_EQ(value, 0x12345678u);
    REQUIRE(memory::protect(word, page, memory::Prot::None));
    value = 0xabcdef01;
    CHECK(!memory::atomic_load_u32(word, value));
    CHECK_EQ(value, 0xabcdef01u);
    CHECK(!memory::atomic_store_u32(word, 0));
    REQUIRE(memory::decommit(word, page));
    CHECK(!memory::atomic_load_u32(word, value));
    CHECK(!memory::atomic_store_u32(word, 0));
    REQUIRE(memory::commit(word, page));
    CHECK(memory::atomic_store_u32(word, 7));
    memory::vm_set(word, page, prior.state, prior.perm);
}

NXTEST(mutex_svcs_validate_access_before_owner_and_preserve_the_lost_race_path) {
    Scope scope;
    GuestMain main;
    REQUIRE(main.handle != 0);
    const uint64_t page = static_cast<uint64_t>(sysconf(_SC_PAGESIZE));
    const uint64_t word = nxrt::mem::alloc_kernel(page);
    REQUIRE(word != 0);
    REQUIRE(nxrt::mem::atomic_store_u32(word, 0));
    CHECK_EQ(mutex_lock(0xdead, word, 7), k::kOk);
    CHECK_EQ(mutex_lock(main.handle, word + 1, 7), k::kInvalidAddress);
    CHECK_EQ(mutex_lock(main.handle, nxrt::mem::kGuestVaEnd + 1, 7), k::kInvalidMemoryState);
    Pair event;
    REQUIRE(event.create());
    for (uint32_t owner : {0xdeadu, event.read, k::kPseudoCurrentThread, k::kPseudoCurrentProcess}) {
        REQUIRE(nxrt::mem::atomic_store_u32(word, owner | k::kHandleWaitMask));
        CHECK_EQ(mutex_lock(owner, word, 7), k::kInvalidHandle);
    }
    REQUIRE(nxrt::mem::atomic_store_u32(word, 0));
    REQUIRE(nxrt::mem::protect(word, page, nxrt::mem::Prot::R));
    CHECK_EQ(mutex_lock(0xdead, word, 7), k::kOk);
    CHECK_EQ(mutex_unlock(word), k::kInvalidMemoryState);
    REQUIRE(nxrt::mem::protect(word, page, nxrt::mem::Prot::None));
    CHECK_EQ(mutex_lock(0xdead, word, 7), k::kInvalidMemoryState);
    CHECK_EQ(mutex_unlock(word), k::kInvalidMemoryState);
    REQUIRE(nxrt::mem::protect(word, page, nxrt::mem::Prot::RW));
}

NXTEST(mutex_svcs_scope_waiters_to_retained_owners_and_handoff_verbatim_tags) {
    Scope scope;
    GuestMain main;
    REQUIRE(main.handle != 0);
    const uint64_t word = nxrt::mem::alloc_kernel(0x1000);
    REQUIRE(word != 0);
    REQUIRE(nxrt::mem::atomic_store_u32(word, main.handle | k::kHandleWaitMask));
    MutexWait low;
    low.word = word;
    low.owner = main.handle;
    low.release = true;
    const uint32_t low_handle = start_mutex_waiter(low, 50);
    REQUIRE(wait_until([] { return queued("owned mutex", 1); }));
    MutexWait high;
    high.word = word;
    high.owner = main.handle;
    high.tag = 0x13579;
    const uint32_t high_handle = start_mutex_waiter(high, 35);
    REQUIRE(wait_until([] { return queued("owned mutex", 2); }));
    CHECK_EQ(priority(main.handle), 35);
    MutexWait other;
    other.word = word;
    other.unlock_only = true;
    const uint32_t other_handle = start_mutex_waiter(other);
    join(other_handle);
    CHECK_EQ(other.result, k::kOk);
    CHECK(queued("owned mutex", 2));
    CHECK(!low.entered && !high.entered);
    REQUIRE(nxrt::mem::atomic_store_u32(word, main.handle | k::kHandleWaitMask));
    k::handle_close(main.handle);
    CHECK_EQ(priority(k::kPseudoCurrentThread), 35);
    bool suspended;
    {
        nxrt::lifecycle::Boundary boundary(nxrt::lifecycle::BoundaryKind::Svc);
        const bool quiet = nxrt::lifecycle::begin_quiescent_wait();
        const auto generation = nxrt::lifecycle::set_suspended(true);
        suspended = nxrt::lifecycle::wait_suspended(generation, 1000);
        nxrt::lifecycle::set_suspended(false);
        if (quiet) nxrt::lifecycle::end_quiescent_wait();
    }
    CHECK(suspended);
    CHECK_EQ(mutex_unlock(word), k::kOk);
    REQUIRE(wait_until([&] { return high.entered.load(); }));
    CHECK_EQ(high.observed_word, high.tag | k::kHandleWaitMask);
    CHECK(!low.entered);
    CHECK_EQ(priority(k::kPseudoCurrentThread), 44);
    high.release = true;
    join(high_handle);
    join(low_handle);
    CHECK_EQ(high.result, k::kOk);
    CHECK_EQ(high.unlock_result, k::kOk);
    CHECK_EQ(low.result, k::kOk);
    CHECK_EQ(low.unlock_result, k::kOk);
    CHECK_EQ(low.observed_word, low.tag);
    uint32_t value = ~0u;
    REQUIRE(nxrt::mem::atomic_load_u32(word, value));
    CHECK_EQ(value, 0u);
}

NXTEST(mutex_handoff_rechecks_permissions_after_parking_and_wakes_with_the_fault) {
    Scope scope;
    GuestMain main;
    REQUIRE(main.handle != 0);
    const uint64_t page = static_cast<uint64_t>(sysconf(_SC_PAGESIZE));
    const uint64_t word = nxrt::mem::alloc_kernel(page);
    REQUIRE(word != 0);
    for (unsigned mode = 0; mode < 3; ++mode) {
        REQUIRE(nxrt::mem::atomic_store_u32(word, main.handle | k::kHandleWaitMask));
        MutexWait waiter;
        waiter.word = word;
        waiter.owner = main.handle;
        const uint32_t handle = start_mutex_waiter(waiter);
        REQUIRE(wait_until([] { return queued("owned mutex", 1); }));
        MutexWait remaining;
        remaining.word = word;
        remaining.owner = main.handle;
        const uint32_t remaining_handle = start_mutex_waiter(remaining, 50);
        REQUIRE(wait_until([] { return queued("owned mutex", 2); }));
        if (mode == 2) REQUIRE(nxrt::mem::decommit(word, page));
        else REQUIRE(nxrt::mem::protect(word, page, mode ? nxrt::mem::Prot::None : nxrt::mem::Prot::R));
        CHECK_EQ(mutex_unlock(word), k::kInvalidMemoryState);
        join(handle);
        join(remaining_handle);
        CHECK_EQ(waiter.result, k::kInvalidMemoryState);
        CHECK_EQ(remaining.result, k::kInvalidState);
        CHECK(!waiter.entered);
        CHECK(queued("owned mutex", 0));
        if (mode == 2) REQUIRE(nxrt::mem::commit(word, page));
        else REQUIRE(nxrt::mem::protect(word, page, nxrt::mem::Prot::RW));
    }
}

NXTEST(mutex_priority_donation_propagates_and_owner_exit_does_not_fake_a_word_release) {
    Scope scope;
    GuestMain main;
    REQUIRE(main.handle != 0);
    const uint64_t first = nxrt::mem::alloc_kernel(0x1000);
    const uint64_t second = nxrt::mem::alloc_kernel(0x1000);
    REQUIRE(first != 0 && second != 0);
    REQUIRE(nxrt::mem::atomic_store_u32(first, main.handle | k::kHandleWaitMask));
    MutexWait middle;
    middle.word = first;
    middle.owner = main.handle;
    const uint32_t middle_handle = start_mutex_waiter(middle, 50);
    REQUIRE(wait_until([] { return queued("owned mutex", 1); }));
    REQUIRE(nxrt::mem::atomic_store_u32(second, middle_handle | k::kHandleWaitMask));
    MutexWait best;
    best.word = second;
    best.owner = middle_handle;
    const uint32_t best_handle = start_mutex_waiter(best, 30);
    REQUIRE(wait_until([] { return queued("owned mutex", 2); }));
    CHECK_EQ(priority(main.handle), 30);
    CHECK_EQ(priority(middle_handle), 30);
    CHECK_EQ(mutex_unlock(first), k::kOk);
    REQUIRE(wait_until([&] { return middle.entered.load(); }));
    CHECK_EQ(priority(main.handle), 44);
    middle.release = true;
    join(middle_handle);
    join(best_handle);
    CHECK_EQ(middle.result, k::kOk);
    CHECK_EQ(middle.unlock_result, k::kOk);
    CHECK_EQ(best.result, k::kInvalidState);
    uint32_t value = 0;
    REQUIRE(nxrt::mem::atomic_load_u32(second, value));
    CHECK_EQ(value, middle_handle | k::kHandleWaitMask);
    CHECK(queued("owned mutex", 0));
}

NXTEST(process_key_signal_hands_off_by_priority_then_reacquires_through_retained_owners) {
    Scope scope;
    GuestMain main;
    REQUIRE(main.handle != 0);
    const uint64_t word = nxrt::mem::alloc_kernel(0x1000), key = word + 4;
    REQUIRE(word != 0);
    MutexWait low, high;
    low.word = high.word = word;
    low.key = high.key = key + 3;
    low.condition = high.condition = true;
    low.release = true;
    const uint32_t low_handle = start_mutex_waiter(low, 50);
    REQUIRE(wait_until([] { return queued("owned process key", 1); }));
    const uint32_t high_handle = start_mutex_waiter(high, 35);
    REQUIRE(wait_until([] { return queued("owned process key", 2); }));
    {
        nxrt::lifecycle::Boundary boundary(nxrt::lifecycle::BoundaryKind::Svc);
        const bool quiet = nxrt::lifecycle::begin_quiescent_wait();
        const auto generation = nxrt::lifecycle::set_suspended(true);
        const bool paused = nxrt::lifecycle::wait_suspended(generation, 1000);
        nxrt::lifecycle::set_suspended(false);
        if (quiet) nxrt::lifecycle::end_quiescent_wait();
        CHECK(paused);
    }
    REQUIRE(nxrt::mem::atomic_store_u32(word, main.handle));
    process_signal(key + 1, 1);
    CHECK(queued("owned process key", 1) && queued("owned mutex", 1));
    CHECK(!high.entered && !low.entered);
    CHECK_EQ(priority(main.handle), 35);
    k::handle_close(main.handle);
    CHECK_EQ(mutex_unlock(word), k::kOk);
    REQUIRE(wait_until([&] { return high.entered.load(); }));
    CHECK_EQ(high.observed_word, high.tag);
    CHECK(!low.entered);
    process_signal(key, 0);
    CHECK(queued("owned process key", 0) && queued("owned mutex", 1));
    uint32_t value = ~0u;
    REQUIRE(nxrt::mem::atomic_load_u32(key, value));
    CHECK_EQ(value, 0u);
    high.release = true;
    join(high_handle);
    join(low_handle);
    CHECK_EQ(high.result, k::kOk);
    CHECK_EQ(high.unlock_result, k::kOk);
    CHECK_EQ(low.result, k::kOk);
    CHECK_EQ(low.unlock_result, k::kOk);
    REQUIRE(nxrt::mem::atomic_load_u32(word, value));
    CHECK_EQ(value, 0u);
}

NXTEST(process_key_zero_timeout_publishes_and_unlocks_but_subtick_positive_waits_do_not_expire) {
    Scope scope;
    GuestMain main;
    REQUIRE(main.handle != 0);
    const uint64_t word = nxrt::mem::alloc_kernel(0x1000), key = word + 4;
    REQUIRE(word != 0);
    REQUIRE(nxrt::mem::atomic_store_u32(word, main.handle));
    CHECK_EQ(process_wait(word + 1, key, main.handle, 0), k::kInvalidAddress);
    CHECK_EQ(process_wait(nxrt::mem::kGuestVaEnd + 1, key, main.handle, 0), k::kInvalidPointer);
    CHECK_EQ(process_wait(word, key + 1, main.handle, 0), k::kTimedOut);
    uint32_t value = ~0u;
    REQUIRE(nxrt::mem::atomic_load_u32(word, value));
    CHECK_EQ(value, 0u);
    REQUIRE(nxrt::mem::atomic_load_u32(key, value));
    CHECK_EQ(value, 1u);
    process_signal(key + 3, 0);
    REQUIRE(nxrt::mem::atomic_load_u32(key, value));
    CHECK_EQ(value, 0u);
    for (const int64_t timeout : {int64_t{1}, std::numeric_limits<int64_t>::max()}) {
        MutexWait waiter;
        waiter.word = word;
        waiter.key = key;
        waiter.condition = true;
        waiter.timeout = timeout;
        waiter.release = true;
        const uint32_t handle = start_mutex_waiter(waiter);
        REQUIRE(wait_until([] { return queued("owned process key", 1); }));
        process_signal(key, -1);
        join(handle);
        CHECK_EQ(waiter.result, k::kOk);
        CHECK_EQ(waiter.unlock_result, k::kOk);
    }
}

NXTEST(process_key_timeout_never_reacquires_and_unlinks_any_donated_owner) {
    Scope scope;
    GuestMain main;
    REQUIRE(main.handle != 0);
    const uint64_t word = nxrt::mem::alloc_kernel(0x1000), key = word + 4;
    REQUIRE(word != 0);
    for (bool signaled : {false, true}) {
        MutexWait waiter;
        waiter.word = word;
        waiter.key = key;
        waiter.condition = true;
        waiter.timeout = 100000000;
        const uint32_t handle = start_mutex_waiter(waiter, 35);
        REQUIRE(wait_until([] { return queued("owned process key", 1); }));
        if (signaled) {
            REQUIRE(nxrt::mem::atomic_store_u32(word, main.handle));
            process_signal(key, -1);
            CHECK(queued("owned mutex", 1));
            CHECK_EQ(priority(main.handle), 35);
        }
        join(handle);
        CHECK_EQ(waiter.result, k::kTimedOut);
        CHECK(!waiter.entered);
        CHECK(queued("owned process key", 0) && queued("owned mutex", 0));
        CHECK_EQ(priority(main.handle), 44);
        uint32_t value = ~0u;
        REQUIRE(nxrt::mem::atomic_load_u32(word, value));
        CHECK_EQ(value, signaled ? main.handle | k::kHandleWaitMask : 0u);
        REQUIRE(nxrt::mem::atomic_load_u32(key, value));
        CHECK_EQ(value, signaled ? 0u : 1u);
        CHECK_EQ(mutex_unlock(word), k::kOk);
        process_signal(key, 0);
    }
}

NXTEST(process_key_signal_rechecks_memory_rejects_pseudo_owners_and_tolerates_advisory_key_faults) {
    Scope scope;
    GuestMain main;
    REQUIRE(main.handle != 0);
    const uint64_t page = static_cast<uint64_t>(sysconf(_SC_PAGESIZE));
    const uint64_t word = nxrt::mem::alloc_kernel(page);
    const uint64_t key = nxrt::mem::alloc_kernel(page);
    REQUIRE(word != 0 && key != 0);
    for (unsigned mode = 0; mode < 5; ++mode) {
        MutexWait waiter;
        waiter.word = word;
        waiter.key = mode == 4 ? nxrt::mem::kGuestVaEnd + 1 : key;
        waiter.condition = true;
        waiter.release = true;
        const uint32_t handle = start_mutex_waiter(waiter);
        REQUIRE(wait_until([] { return queued("owned process key", 1); }));
        if (mode == 0) REQUIRE(nxrt::mem::protect(word, page, nxrt::mem::Prot::R));
        if (mode == 1) REQUIRE(nxrt::mem::protect(word, page, nxrt::mem::Prot::None));
        if (mode == 2) REQUIRE(nxrt::mem::decommit(word, page));
        if (mode == 3) REQUIRE(nxrt::mem::atomic_store_u32(word, k::kPseudoCurrentThread));
        CHECK(queued("owned process key", 1));
        process_signal(waiter.key, -1);
        join(handle);
        CHECK_EQ(waiter.result, mode < 3 ? k::kInvalidMemoryState : mode == 3 ? k::kInvalidState : k::kOk);
        CHECK(queued("owned process key", 0) && queued("owned mutex", 0));
        if (mode == 2) REQUIRE(nxrt::mem::commit(word, page));
        else if (mode < 2) REQUIRE(nxrt::mem::protect(word, page, nxrt::mem::Prot::RW));
    }
}

NXTEST(process_key_release_fault_still_wakes_the_selected_mutex_waiter_successfully) {
    Scope scope;
    GuestMain main;
    REQUIRE(main.handle != 0);
    const uint64_t page = static_cast<uint64_t>(sysconf(_SC_PAGESIZE));
    const uint64_t word = nxrt::mem::alloc_kernel(page), key = nxrt::mem::alloc_kernel(page);
    REQUIRE(word != 0 && key != 0);
    REQUIRE(nxrt::mem::atomic_store_u32(word, main.handle | k::kHandleWaitMask));
    MutexWait waiter;
    waiter.word = word;
    waiter.owner = main.handle;
    waiter.release = true;
    const uint32_t handle = start_mutex_waiter(waiter);
    REQUIRE(wait_until([] { return queued("owned mutex", 1); }));
    REQUIRE(nxrt::mem::protect(word, page, nxrt::mem::Prot::R));
    CHECK_EQ(process_wait(word, key, main.handle, 0), k::kInvalidMemoryState);
    join(handle);
    CHECK_EQ(waiter.result, k::kOk);
    CHECK_EQ(waiter.unlock_result, k::kInvalidMemoryState);
    REQUIRE(nxrt::mem::protect(word, page, nxrt::mem::Prot::RW));
    process_signal(key, 0);
}
#endif

NXTEST(event_endpoints_share_state_enforce_access_and_survive_peer_close) {
    Scope scope;
    Pair pair;
    REQUIRE(pair.create());
    auto w = k::handle_as<k::KEvent>(pair.write);
    auto r = k::handle_as<k::KEvent>(pair.read);
    REQUIRE(w && r);
    CHECK(w->state == r->state);
    CHECK(w->writable);
    CHECK(!r->writable);
    CHECK(!r->signaled());
#ifndef _WIN32
    CHECK_EQ(call(0x11, pair.read), k::kInvalidHandle);
    CHECK(!r->signaled());
    CHECK_EQ(call(0x17, pair.write), k::kInvalidHandle);
#endif
    CHECK_EQ(call(0x17, pair.read), k::kInvalidState);
    CHECK_EQ(call(0x11, pair.write), k::kOk);
    CHECK(r->signaled());
#ifndef _WIN32
    CHECK_EQ(call(0x17, pair.write), k::kInvalidHandle);
    CHECK(r->signaled());
#endif
    CHECK_EQ(call(0x17, pair.read), k::kOk);
    CHECK(!w->signaled());
    CHECK_EQ(call(0x17, pair.read), k::kInvalidState);
    for (uint32_t endpoint : {pair.read, pair.write}) {
        CHECK_EQ(call(0x11, pair.write), k::kOk);
        CHECK_EQ(call(0x12, endpoint), k::kOk);
        CHECK(!r->signaled());
    }
    CHECK_EQ(call(0x11, pair.write), k::kOk);
    k::handle_close(pair.write);
    CHECK_EQ(call(0x11, pair.write), k::kInvalidHandle);
    CHECK(r->signaled());
    CHECK_EQ(call(0x17, pair.read), k::kOk);
    const uint32_t thread = k::handle_add(std::make_shared<k::KThread>());
    for (uint32_t number : {0x11u, 0x12u, 0x17u}) {
        CHECK_EQ(call(number, 0), k::kInvalidHandle);
        CHECK_EQ(call(number, thread), k::kInvalidHandle);
    }
    CHECK_EQ(call(0x19, pair.read), k::kInvalidHandle);
}

#ifndef _WIN32
NXTEST(reset_signal_consumes_each_signal_once_under_contention) {
    Scope scope;
    Pair pair;
    REQUIRE(pair.create());
    constexpr int workers = 4, rounds = 128;
    std::barrier gate(workers + 1);
    std::atomic<int> consumed{0}, unexpected{0};
    std::vector<std::thread> threads;
    for (int i = 0; i < workers; ++i) {
        threads.emplace_back([&] {
            for (int round = 0; round < rounds; ++round) {
                gate.arrive_and_wait();
                const uint32_t rc = call(0x17, pair.read);
                if (rc == k::kOk) ++consumed;
                else if (rc != k::kInvalidState) ++unexpected;
                gate.arrive_and_wait();
            }
        });
    }
    for (int round = 0; round < rounds; ++round) {
        CHECK_EQ(call(0x11, pair.write), k::kOk);
        gate.arrive_and_wait();
        gate.arrive_and_wait();
        CHECK_EQ(consumed.load(), round + 1);
    }
    for (auto& thread : threads) thread.join();
    CHECK_EQ(unexpected.load(), 0);
    CHECK_EQ(call(0x17, pair.read), k::kInvalidState);
}
#endif

NXTEST(event_pair_handle_exhaustion_rolls_back_first_endpoint) {
    Scope scope;
    std::vector<uint32_t> handles;
    auto object = std::make_shared<k::KEvent>();
    while (const uint32_t h = k::handle_add(object)) handles.push_back(h);
    REQUIRE(!handles.empty());
    k::handle_close(handles.back());
    handles.pop_back();
    const size_t count = k::handle_count();
    ::Ctx c{};
    c.x[1] = 0x1122334455667788;
    c.x[2] = 0x8877665544332211;
    nxrt::svc_dispatch(&c, 0x45);
    CHECK_EQ(c.x[0], k::kOutOfHandles);
    CHECK_EQ(c.x[1], 0x1122334455667788ull);
    CHECK_EQ(c.x[2], 0x8877665544332211ull);
    CHECK_EQ(k::handle_count(), count);
    const uint32_t last = k::handle_add(object);
    CHECK(last != 0);
    CHECK_EQ(k::handle_add(object), 0u);
}

NXTEST(readable_event_wait_wakes_times_out_and_cancels) {
    Scope scope;
    REQUIRE(nxrt::mem::init());
    Pair pair;
    REQUIRE(pair.create());
    const uint64_t list = nxrt::mem::alloc_kernel(0x1000);
    REQUIRE(list != 0);
    *reinterpret_cast<uint32_t*>(list) = pair.read;
    Wait wake;
    wake.list = list;
    const uint32_t first = create_waiter(wake);
    REQUIRE(first != 0);
    REQUIRE(k::thread_start(first) == k::kOk);
    CHECK(wait_until(waiting));
#ifndef _WIN32
    const uint64_t generation = nxrt::lifecycle::set_suspended(true);
    CHECK(nxrt::lifecycle::wait_suspended(generation, 5000));
#endif
    CHECK_EQ(call(0x11, pair.write), k::kOk);
#ifndef _WIN32
    CHECK(wait_until([] { return nxrt::lifecycle::snapshot().parked != 0; }));
    CHECK(!wake.returned.load());
    nxrt::lifecycle::set_suspended(false);
#endif
    join(first);
    CHECK_EQ(wake.result, k::kOk);
    CHECK_EQ(wake.index, uint64_t{0});
    CHECK_EQ(call(0x17, pair.read), k::kOk);

    Wait timeout;
    timeout.list = list;
    timeout.timeout = 2000000;
    const uint32_t second = create_waiter(timeout);
    REQUIRE(second != 0);
    REQUIRE(k::thread_start(second) == k::kOk);
    join(second);
    CHECK_EQ(timeout.result, k::kTimedOut);
    CHECK_EQ(timeout.index, uint64_t{UINT32_MAX});

    Wait cancelled;
    cancelled.list = list;
    const uint32_t third = create_waiter(cancelled);
    REQUIRE(third != 0);
    REQUIRE(k::thread_start(third) == k::kOk);
    CHECK(wait_until(waiting));
    CHECK_EQ(call(0x19, third), k::kOk);
    join(third);
    CHECK_EQ(cancelled.result, k::kCancelled);
    CHECK_EQ(cancelled.retry_result, k::kTimedOut);
    CHECK_EQ(call(0x19, 0), k::kInvalidHandle);

    Wait pending;
    pending.list = list;
    const uint32_t fourth = create_waiter(pending);
    REQUIRE(fourth != 0);
    CHECK_EQ(call(0x19, fourth), k::kOk);
    REQUIRE(k::thread_start(fourth) == k::kOk);
    join(fourth);
    CHECK_EQ(pending.result, k::kCancelled);
    CHECK_EQ(pending.retry_result, k::kTimedOut);
}

#ifndef _WIN32
NXTEST(address_svc_conditions_permissions_and_signed_wraparound) {
    Scope scope;
    GuestMain main;
    REQUIRE(main.handle);
    const uint64_t page = static_cast<uint64_t>(sysconf(_SC_PAGESIZE));
    const uint64_t addr = nxrt::mem::alloc_kernel(page);
    REQUIRE(addr);
    CHECK_EQ(address_wait(addr, 0, 0, 0), k::kInvalidState);
    CHECK_EQ(address_wait(addr, 1, 0, 0), k::kInvalidState);
    CHECK_EQ(address_wait(addr, 2, 1, 0), k::kInvalidState);
    CHECK_EQ(address_wait(addr, 0, 1, 0), k::kTimedOut);
    CHECK_EQ(address_wait(addr, 2, 0, 0), k::kTimedOut);
    CHECK_EQ(address_wait(addr + 1, 2, 0, 0), k::kInvalidAddress);
    CHECK_EQ(address_signal(addr + 1, 0, 0, 1), k::kInvalidAddress);
    CHECK_EQ(address_wait(addr, 3, 0, 0), k::kInvalidEnum);
    CHECK_EQ(address_signal(addr, 3, 0, 1), k::kInvalidEnum);
    for (uint64_t bad : {uint64_t{0}, nxrt::mem::kGuestVaEnd}) {
        CHECK_EQ(address_wait(bad, 2, 0, 0), k::kInvalidMemoryState);
        CHECK_EQ(address_signal(bad, 1, 0, 1), k::kInvalidMemoryState);
    }
    REQUIRE(nxrt::mem::protect(addr, page, nxrt::mem::Prot::R));
    CHECK_EQ(address_wait(addr, 0, 1, 0), k::kTimedOut);
    CHECK_EQ(address_wait(addr, 2, 0, 0), k::kTimedOut);
    CHECK_EQ(address_wait(addr, 1, 1, 0), k::kInvalidMemoryState);
    CHECK_EQ(address_signal(addr, 1, 0, 1), k::kInvalidMemoryState);
    CHECK_EQ(address_signal(addr, 2, 0, 1), k::kInvalidMemoryState);
    REQUIRE(nxrt::mem::protect(addr, page, nxrt::mem::Prot::None));
    CHECK_EQ(address_wait(addr, 2, 0, 0), k::kInvalidMemoryState);
    REQUIRE(nxrt::mem::protect(addr, page, nxrt::mem::Prot::RW));
    REQUIRE(nxrt::mem::atomic_store_u32(addr, 0x7fffffffu));
    CHECK_EQ(address_signal(addr, 1, INT32_MAX, 1), k::kOk);
    uint32_t value = 0;
    REQUIRE(nxrt::mem::atomic_load_u32(addr, value));
    CHECK_EQ(value, 0x80000000u);
    CHECK_EQ(address_wait(addr, 1, 0, 0), k::kTimedOut);
    REQUIRE(nxrt::mem::atomic_load_u32(addr, value));
    CHECK_EQ(value, 0x7fffffffu);
    CHECK_EQ(address_signal(addr, 2, INT32_MAX, 0), k::kOk);
    REQUIRE(nxrt::mem::atomic_load_u32(addr, value));
    CHECK_EQ(value, 0x80000000u);
    CHECK_EQ(address_signal(addr, 1, 0, 1), k::kInvalidState);
    const auto start = std::chrono::steady_clock::now();
    CHECK_EQ(address_wait(addr, 2, INT32_MIN, 10000000), k::kTimedOut);
    CHECK(std::chrono::steady_clock::now() - start >= std::chrono::milliseconds(10));
    CHECK(queued("WaitForAddress", 0));
}

NXTEST(address_svc_extreme_deadline_and_broadcast_preserve_lifecycle_gate) {
    Scope scope;
    REQUIRE(nxrt::mem::init());
    const uint64_t addr = nxrt::mem::alloc_kernel(0x1000);
    REQUIRE(addr != 0);
    REQUIRE(nxrt::mem::atomic_store_u32(addr, 0x80000000u));
    AddressWait a, b;
    a.word = b.word = addr;
    a.value = b.value = INT32_MIN;
    a.timeout = std::numeric_limits<int64_t>::max();
    const uint32_t first = start_word_waiter(a), second = start_word_waiter(b);
    CHECK(wait_until([] { return queued("WaitForAddress", 2); }));
    const uint64_t generation = nxrt::lifecycle::set_suspended(true);
    CHECK(nxrt::lifecycle::wait_suspended(generation, 5000));
    CHECK_EQ(address_signal(addr, 2, INT32_MIN, 0), k::kOk);
    uint32_t word = 0;
    REQUIRE(nxrt::mem::atomic_load_u32(addr, word));
    CHECK_EQ(word, 0x7fffffffu);  // broadcast decrements once, not twice
    CHECK(!a.returned.load() && !b.returned.load());
    nxrt::lifecycle::set_suspended(false);
    join(first);
    join(second);
    CHECK_EQ(a.result, k::kOk);
    CHECK_EQ(b.result, k::kOk);
}

NXTEST(address_wait_diagnostics_do_not_read_a_decommitted_word) {
    Scope scope;
    REQUIRE(nxrt::mem::init());
    AddressWait wait;
    wait.word = nxrt::mem::alloc_kernel(0x1000);
    REQUIRE(wait.word != 0);
    const uint32_t handle = start_word_waiter(wait);
    CHECK(wait_until([] { return queued("WaitForAddress"); }));
    CHECK(nxrt::mem::decommit(wait.word, 0x1000));
    CHECK(!nxrt::mem::is_mapped(wait.word, 4));
    CHECK(queued("WaitForAddress"));
    // Plain signaling only looks up the address in the queue, not its contents.
    CHECK_EQ(address_signal(wait.word, 0, 0, 1), k::kOk);
    join(handle);
    CHECK_EQ(wait.result, k::kOk);
}

NXTEST(address_svc_modifying_signals_recheck_memory_and_leave_failed_waiters_queued) {
    Scope scope;
    REQUIRE(nxrt::mem::init());
    const uint64_t page = static_cast<uint64_t>(sysconf(_SC_PAGESIZE));
    AddressWait wait;
    wait.word = nxrt::mem::alloc_kernel(page);
    wait.value = 1; // observed boot tuple: type2/value1/timeout-1
    REQUIRE(wait.word);
    REQUIRE(nxrt::mem::atomic_store_u32(wait.word, 1));
    const auto handle = start_word_waiter(wait);
    CHECK(wait_until([] { return queued("WaitForAddress"); }));
    REQUIRE(nxrt::mem::protect(wait.word, page, nxrt::mem::Prot::R));
    CHECK_EQ(address_signal(wait.word, 1, 1, 1), k::kInvalidMemoryState);
    CHECK_EQ(address_signal(wait.word, 2, 1, 1), k::kInvalidMemoryState);
    CHECK(queued("WaitForAddress") && !wait.returned);
    REQUIRE(nxrt::mem::protect(wait.word, page, nxrt::mem::Prot::RW));
    CHECK_EQ(address_signal(wait.word, 1, 0, 1), k::kInvalidState);
    CHECK(queued("WaitForAddress") && !wait.returned);
    CHECK_EQ(address_signal(wait.word, 1, 1, 1), k::kOk);
    join(handle);
    uint32_t word = 0;
    REQUIRE(nxrt::mem::atomic_load_u32(wait.word, word));
    CHECK_EQ(word, 2u);
    CHECK_EQ(wait.result, k::kOk);
}

NXTEST(address_svc_count_modification_wakes_priority_then_fifo) {
    Scope scope;
    REQUIRE(nxrt::mem::init());
    const uint64_t addr = nxrt::mem::alloc_kernel(0x1000);
    REQUIRE(addr);
    REQUIRE(nxrt::mem::atomic_store_u32(addr, 7));
    AddressWait low, first, second;
    low.word = first.word = second.word = addr;
    low.value = first.value = second.value = 7;
    const auto low_handle = start_word_waiter(low, 50);
    CHECK(wait_until([] { return queued("WaitForAddress", 1); }));
    const auto first_handle = start_word_waiter(first, 35);
    CHECK(wait_until([] { return queued("WaitForAddress", 2); }));
    const auto second_handle = start_word_waiter(second, 35);
    CHECK(wait_until([] { return queued("WaitForAddress", 3); }));
    CHECK_EQ(address_signal(addr, 2, 7, 1), k::kOk);
    join(first_handle);
    CHECK(!low.returned && !second.returned);
    CHECK_EQ(address_signal(addr, 2, 7, 1), k::kOk);
    join(second_handle);
    CHECK(!low.returned);
    CHECK_EQ(address_signal(addr, 2, 7, 1), k::kOk);
    join(low_handle);
    uint32_t word = 0;
    REQUIRE(nxrt::mem::atomic_load_u32(addr, word));
    CHECK_EQ(word, 6u);
    CHECK_EQ(address_signal(addr, 2, 6, 1), k::kOk);
    REQUIRE(nxrt::mem::atomic_load_u32(addr, word));
    CHECK_EQ(word, 7u);
    CHECK(first.result == k::kOk && second.result == k::kOk && low.result == k::kOk);
}

NXTEST(extreme_wait_synchronization_deadline_is_not_an_immediate_timeout) {
    Scope scope;
    REQUIRE(nxrt::mem::init());
    Pair pair;
    REQUIRE(pair.create());
    Wait wait;
    wait.list = nxrt::mem::alloc_kernel(0x1000);
    REQUIRE(wait.list != 0);
    *reinterpret_cast<uint32_t*>(wait.list) = pair.read;
    wait.timeout = std::numeric_limits<int64_t>::max();
    const uint32_t handle = create_waiter(wait);
    REQUIRE(handle != 0);
    REQUIRE(k::thread_start(handle) == k::kOk);
    CHECK(wait_until(waiting));
    CHECK(!wait.returned.load());
    CHECK_EQ(call(0x11, pair.write), k::kOk);
    join(handle);
    CHECK_EQ(wait.result, k::kOk);
}
#endif
