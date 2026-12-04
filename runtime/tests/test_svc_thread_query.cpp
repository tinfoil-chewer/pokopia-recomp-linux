// SPDX-License-Identifier: GPL-3.0-or-later
#include <memory>
#include <atomic>
#ifndef _WIN32
#include <sched.h>
#endif

#include "nxrt/dispatch.h"
#include "nxrt/kernel.h"
#include "nxrt/memory.h"
#include "nxrt/svc.h"
#include "test_framework.h"
NXTEST_GROUP(svc_thread_query)

namespace k = nxrt::kernel;

namespace {
std::atomic<bool> worker_contract{false};
#ifndef _WIN32
std::atomic<bool> worker_affinity{false};
std::atomic<int> expected_cpu{-1};
#endif
void svc_worker(::Ctx* c) {
    worker_contract = c == k::current_ctx() && c->x[0] == 42 && c->x[31] &&
                      c->tpidr && c->tpidrro && k::current_thread();
#ifndef _WIN32
    cpu_set_t actual;
    worker_affinity = sched_getaffinity(0, sizeof actual, &actual) == 0 && CPU_COUNT(&actual) == 1 &&
                      CPU_ISSET(expected_cpu.load(), &actual);
#endif
    nxrt::svc_dispatch(c, 0x0A);
}
}

NXTEST(thread_lifecycle_enters_guest_with_real_context_and_exits) {
    nxrt::svc_init();
    REQUIRE(nxrt::mem::init());
#ifndef _WIN32
    cpu_set_t allowed;
    REQUIRE(sched_getaffinity(0, sizeof allowed, &allowed) == 0);
    for (int cpu = 0; cpu < CPU_SETSIZE; ++cpu)
        if (CPU_ISSET(cpu, &allowed)) { expected_cpu = cpu; break; }
#endif
    nxrt::fn_register(0x100000, svc_worker);
    ::Ctx c{};
    c.x[1] = 0x100000;
    c.x[2] = 42;
    c.x[3] = nxrt::mem::alloc_kernel(0x4000) + 0x4000;
    c.x[4] = 64;
    c.x[5] = static_cast<uint32_t>(-2);
    nxrt::svc_dispatch(&c, 0x08);
    CHECK_EQ(c.x[0], k::kInvalidPriority);
    c.x[4] = 44;
    c.x[5] = 8;
    nxrt::svc_dispatch(&c, 0x08);
    CHECK_EQ(c.x[0], k::kInvalidCoreId);
    c.x[5] = static_cast<uint32_t>(-2);
    nxrt::svc_dispatch(&c, 0x08);
    CHECK_EQ(c.x[0], k::kOk);
    const auto h = static_cast<uint32_t>(c.x[1]);
    REQUIRE(h != 0);
    CHECK(!k::handle_as<k::KThread>(h)->started);
#ifndef _WIN32
    c.x[0] = h;
    c.x[1] = 0;
    c.x[2] = 0;
    nxrt::svc_dispatch(&c, 0x0F);
    CHECK_EQ(c.x[0], k::kInvalidCombination);
    c.x[0] = h;
    c.x[2] = 1;
    nxrt::svc_dispatch(&c, 0x0F);
    CHECK_EQ(c.x[0], k::kOk);
#endif
    c.x[0] = 0xabcdef0000000000ull | h;
    nxrt::svc_dispatch(&c, 0x09);
    CHECK_EQ(c.x[0], k::kOk);
    REQUIRE(k::thread_join(h, 5000));
    CHECK(worker_contract.load());
#ifndef _WIN32
    CHECK(worker_affinity.load());
#endif
    CHECK(k::handle_as<k::KThread>(h)->exited.load());
    const uint32_t adopted = k::main_thread_adopt(0x100000, "wait-query");
    REQUIRE(adopted != 0);
    const auto list = nxrt::mem::alloc_kernel(0x1000);
    *reinterpret_cast<uint32_t*>(list) = h;
    c.x[1] = list;
    c.x[2] = 65;
    c.x[3] = 0;
    nxrt::svc_dispatch(&c, 0x18);
    CHECK_EQ(c.x[0], k::kOutOfRange);
    c.x[1] = list;
    c.x[2] = 1;
    nxrt::svc_dispatch(&c, 0x18);
    CHECK_EQ(c.x[0], k::kOk);
    CHECK_EQ(c.x[1], uint64_t{0});
    k::main_thread_release();
    k::handle_close(adopted);
    c.x[0] = h;
    nxrt::svc_dispatch(&c, 0x09);
    CHECK_EQ(c.x[0], k::kInvalidState);
    k::handle_close(h);
    c.x[0] = h;
    nxrt::svc_dispatch(&c, 0x09);
    CHECK_EQ(c.x[0], k::kInvalidHandle);
    k::kernel_reset();
    nxrt::fn_clear();
    nxrt::mem::shutdown();
}

NXTEST(priority_query_uses_thread_metadata_and_register_contract) {
    nxrt::svc_init();
    auto t = std::make_shared<k::KThread>();
    const uint32_t h = k::handle_add(t);
    CHECK(h != 0);
    for (int priority : {0, 28, 44, 63}) {
        t->prio = priority;
        ::Ctx c{};
        c.x[0] = ~uint64_t{0};
        c.x[1] = 0xabcdef0000000000ull | h;
        c.x[2] = 0x123456789abcdef0ull;
        nxrt::svc_dispatch(&c, 0x0C);
        CHECK_EQ(c.x[0], k::kOk);
        CHECK_EQ(c.x[1], static_cast<uint64_t>(priority));
        CHECK_EQ(c.x[2], 0x123456789abcdef0ull);
    }
    k::handle_close(h);
}

NXTEST(priority_query_rejects_non_thread_and_closed_handles) {
    nxrt::svc_init();
    const uint32_t event = k::handle_add(std::make_shared<k::KEvent>());
    const uint32_t closed = k::handle_add(std::make_shared<k::KThread>());
    k::handle_close(closed);
    for (uint32_t h : {uint32_t{0}, event, closed, k::kPseudoCurrentProcess, k::kPseudoCurrentThread}) {
        ::Ctx c{};
        c.x[0] = ~uint64_t{0};
        c.x[1] = 0xabcdef0000000000ull | h;
        const auto input = c.x[1];
        nxrt::svc_dispatch(&c, 0x0C);
        CHECK_EQ(c.x[0], k::kInvalidHandle);
        CHECK_EQ(c.x[1], input);
    }
    k::handle_close(event);
}

NXTEST(thread_id_query_preserves_full_id_and_rejects_invalid_handles) {
    nxrt::svc_init();
    auto t = std::make_shared<k::KThread>();
    t->id = 0x123456789abcdef0ull;
    const uint32_t h = k::handle_add(t);
    const uint32_t event = k::handle_add(std::make_shared<k::KEvent>());
    ::Ctx c{};
    c.x[0] = ~uint64_t{0};
    c.x[1] = 0xabcdef0000000000ull | h;
    c.x[2] = 0x1122334455667788ull;
    nxrt::svc_dispatch(&c, 0x25);
    CHECK_EQ(c.x[0], k::kOk);
    CHECK_EQ(c.x[1], t->id);
    CHECK_EQ(c.x[2], 0x1122334455667788ull);
    k::handle_close(h);
    for (uint32_t invalid : {uint32_t{0}, h, event, k::kPseudoCurrentProcess, k::kPseudoCurrentThread}) {
        c.x[0] = ~uint64_t{0};
        c.x[1] = invalid;
        nxrt::svc_dispatch(&c, 0x25);
        CHECK_EQ(c.x[0], k::kInvalidHandle);
        CHECK_EQ(c.x[1], uint64_t{0});
    }
    k::handle_close(event);
}

NXTEST(priority_query_resolves_adopted_caller_after_handle_close) {
    nxrt::svc_init();
    const bool was_initialized = nxrt::mem::initialised();
    const auto h = k::main_thread_adopt(0x100000, "priority-query");
    CHECK(h != 0);
    if (h) {
#ifndef _WIN32
        cpu_set_t original;
        REQUIRE(sched_getaffinity(0, sizeof original, &original) == 0);
        CHECK(k::thread_set_core_mask(*k::current_thread(), 0, 1));
        cpu_set_t narrowed;
        REQUIRE(sched_getaffinity(0, sizeof narrowed, &narrowed) == 0);
        CHECK_EQ(CPU_COUNT(&narrowed), 1);
#endif
        ::Ctx c{};
        c.x[1] = h;
        nxrt::svc_dispatch(&c, 0x0C);
        CHECK_EQ(c.x[0], k::kOk);
        CHECK_EQ(c.x[1], static_cast<uint64_t>(k::current_thread()->prio));
        k::handle_close(h);
        c.x[1] = k::kPseudoCurrentThread;
        nxrt::svc_dispatch(&c, 0x0C);
        CHECK_EQ(c.x[0], k::kOk);
        CHECK_EQ(c.x[1], static_cast<uint64_t>(k::current_thread()->prio));
        c.x[1] = k::kPseudoCurrentThread;
        nxrt::svc_dispatch(&c, 0x25);
        CHECK_EQ(c.x[0], k::kOk);
        CHECK_EQ(c.x[1], k::current_thread()->id);
        k::main_thread_release();
#ifndef _WIN32
        cpu_set_t restored;
        REQUIRE(sched_getaffinity(0, sizeof restored, &restored) == 0);
        CHECK(CPU_EQUAL(&original, &restored));
#endif
        c.x[1] = k::kPseudoCurrentThread;
        nxrt::svc_dispatch(&c, 0x0C);
        CHECK_EQ(c.x[0], k::kInvalidHandle);
        c.x[1] = k::kPseudoCurrentThread;
        nxrt::svc_dispatch(&c, 0x25);
        CHECK_EQ(c.x[0], k::kInvalidHandle);
        CHECK_EQ(c.x[1], uint64_t{0});
    }
    k::kernel_reset();
    if (!was_initialized) nxrt::mem::shutdown();
}
