// SPDX-License-Identifier: GPL-3.0-or-later
#include <chrono>
#include <thread>

#include "nxrt/config.h"
#include "nxrt/kernel.h"
#include "nxrt/memory.h"
#include "nxrt/svc.h"
#include "../../../runtime/tests/test_framework.h"
namespace nxrt { void svc_memory_reset_for_tests(); }
NXTEST_GROUP(bootstrap_info)

NXTEST(system_resource_requires_explicit_metadata_on_posix) {
    nxrt::config_clear();
    nxrt::svc_init();
    ::Ctx c{};
    c.x[1] = 16;
    nxrt::svc_dispatch(&c, 0x29);
    CHECK_EQ(c.x[0], nxrt::kernel::kNotImplemented);
    CHECK_EQ(c.x[1], uint64_t{0});
    const struct { const char* text; uint64_t expected; } cases[] = {{"0", 0}, {"0x200000", 0x200000}};
    for (const auto& test : cases) {
        nxrt::config_set("process", "system_resource_size", test.text);
        c.x[1] = 16;
        c.x[2] = nxrt::kernel::kPseudoCurrentProcess;
        nxrt::svc_dispatch(&c, 0x29);
        CHECK_EQ(c.x[0], nxrt::kernel::kOk);
        CHECK_EQ(c.x[1], test.expected);
    }
    nxrt::config_clear();
}

NXTEST(generic_timer_registers_follow_console_frequency) {
    ::Ctx c{};
    const uint64_t hz = guest_mrs(&c, 0xdf00);
    CHECK_EQ(hz, nxrt::kernel::kTickHzSwitch1);
    const auto host_before = std::chrono::steady_clock::now();
    const uint64_t before = guest_mrs(&c, 0xdf01);
    std::this_thread::sleep_for(std::chrono::milliseconds(20));
    const uint64_t after = guest_mrs(&c, 0xdf02);
    const auto host_after = std::chrono::steady_clock::now();
    CHECK(after >= before);
    const auto elapsed = std::chrono::duration_cast<std::chrono::nanoseconds>(host_after - host_before).count();
    const uint64_t guest_ns = (after - before) * 1000000000ull / hz;
    CHECK(guest_ns >= 19000000ull);
    CHECK(guest_ns <= static_cast<uint64_t>(elapsed) + 1000000ull);
    CHECK(static_cast<uint64_t>(elapsed) <= guest_ns + 1000000ull);
}

NXTEST(memory_permission_restores_noaccess_and_rejects_nondata_or_uncommitted_spans) {
    namespace mem = nxrt::mem;
    mem::shutdown();
    REQUIRE(mem::init());
    nxrt::svc_init();
    const auto base = mem::kMainBase + 0x200000;
    REQUIRE(mem::reserve_fixed(base, 0x10000, "permission fixture"));
    REQUIRE(mem::commit(base, 0x1000));
    mem::vm_set(base, 0x2000, mem::kMemCodeData, 3);
    auto* value = reinterpret_cast<uint32_t*>(base);
    *value = 42;
    auto permission = [](uint64_t size, uint32_t perm) {
        Ctx context{};
        context.x[0] = base;
        context.x[1] = size;
        context.x[2] = perm;
        nxrt::svc_dispatch(&context, 2);
        return context.x[0];
    };
    CHECK_EQ(permission(0x1000, 0), nxrt::kernel::kOk);
    CHECK_EQ(mem::vm_query(base).perm, 0u);
    CHECK_EQ(permission(0x1000, 1), nxrt::kernel::kOk);
    CHECK_EQ(*value, 42u);
    CHECK_EQ(permission(0x2000, 3), nxrt::kernel::kInvalidMemoryState);
    CHECK_EQ(mem::vm_query(base).perm, 1u);
    CHECK_EQ(permission(0x1000, 5), nxrt::kernel::kInvalidPermission);
    CHECK_EQ(permission(0x1000, 3), nxrt::kernel::kOk);
    *value = 73;
    mem::vm_set(base, 0x2000, mem::kMemCodeData, 3);
    Ctx attribute{};
    attribute.x[0] = base;
    attribute.x[1] = 0x1000;
    attribute.x[2] = 16;
    attribute.x[3] = 16;
    nxrt::svc_dispatch(&attribute, 3);
    CHECK_EQ(attribute.x[0], nxrt::kernel::kOk);
    CHECK_EQ(permission(0x1000, 1), nxrt::kernel::kInvalidMemoryState);
    const auto out = mem::alloc_kernel(0x1000);
    REQUIRE(out);
    mem::vm_set(out, 0x1000, mem::kMemStack, 3);
    struct Info { uint64_t base, size; uint32_t type, attribute, permission, ipc, device, padding; };
    auto* info = reinterpret_cast<Info*>(out);
    Ctx query{};
    query.x[0] = out;
    query.x[2] = base;
    nxrt::svc_dispatch(&query, 6);
    CHECK_EQ(query.x[0], nxrt::kernel::kOk);
    CHECK_EQ(info->size, 0x1000u);
    CHECK_EQ(info->attribute, 16u);
    query.x[0] = out;
    query.x[2] = base + 0x1000;
    nxrt::svc_dispatch(&query, 6);
    CHECK_EQ(query.x[0], nxrt::kernel::kOk);
    CHECK_EQ(info->base, base + 0x1000);
    CHECK_EQ(info->attribute, 0u);
    mem::vm_set(base, 0x1000, mem::kMemCode, 3);
    CHECK_EQ(permission(0x1000, 1), nxrt::kernel::kInvalidMemoryState);
    CHECK_EQ(*value, 73u);
    nxrt::svc_memory_reset_for_tests();
    mem::shutdown();
}

NXTEST(query_memory_reports_terminal_inaccessible_block_without_mapping_host_addresses) {
    namespace mem = nxrt::mem;
    REQUIRE(mem::init());
    nxrt::svc_init();
    const uint64_t out = mem::alloc_kernel(0x1000);
    REQUIRE(out);
    mem::vm_set(out, 0x1000, mem::kMemStack, 3);
    struct Info { uint64_t base, size; uint32_t type, attribute, permission, ipc, device, padding; };
    auto* info = reinterpret_cast<Info*>(out);
    const uint64_t addresses[] = {mem::kGuestVaEnd, mem::kGuestVaEnd + 0x1000, ~uint64_t{0}};
    ::Ctx c{};
    for (const auto addr : addresses) {
        c.x[0] = out;
        c.x[1] = 123;
        c.x[2] = addr;
        nxrt::svc_dispatch(&c, 6);
        CHECK_EQ(c.x[0], nxrt::kernel::kOk);
        CHECK_EQ(c.x[1], uint64_t{0});
        CHECK_EQ(info->base, mem::kGuestVaEnd);
        CHECK_EQ(info->base + info->size, uint64_t{0});
        CHECK_EQ(info->type, mem::kMemInaccessible);
        CHECK_EQ(info->permission | info->attribute | info->ipc | info->device, 0u);
    }
    c.x[0] = mem::kGuestVaEnd;
    c.x[2] = mem::kGuestVaEnd;
    nxrt::svc_dispatch(&c, 6);
    CHECK_EQ(c.x[0], nxrt::kernel::kInvalidAddress);
    mem::shutdown();
}

NXTEST(stack_map_preserves_bytes_permissions_and_partial_unmap) {
    namespace mem = nxrt::mem;
    nxrt::svc_memory_reset_for_tests();
    mem::shutdown();
    REQUIRE(mem::init());
    nxrt::svc_init();
    ::Ctx c{};
    c.x[1] = 0x200000;
    nxrt::svc_dispatch(&c, 1);
    CHECK_EQ(c.x[0], nxrt::kernel::kOk);
    const uint64_t src = c.x[1], dst = mem::layout().stack_base + 0x10000;
    *reinterpret_cast<uint64_t*>(src) = 0x1122334455667788ull;
    *reinterpret_cast<uint64_t*>(src + 0x1000) = 0x99aabbccddeeff00ull;
    const auto call = [&](uint32_t number, uint64_t target, uint64_t source, uint64_t size) {
        c.x[0] = target;
        c.x[1] = source;
        c.x[2] = size;
        nxrt::svc_dispatch(&c, number);
        return c.x[0];
    };
    CHECK_EQ(call(4, dst, src, 0x2000), nxrt::kernel::kOk);
    CHECK_EQ(mem::vm_query(src).perm, 0u);
    c.x[0] = src;
    c.x[1] = 0x1000;
    c.x[2] = 3;
    nxrt::svc_dispatch(&c, 2);
    CHECK_EQ(c.x[0], nxrt::kernel::kInvalidMemoryState);
    c.x[0] = dst;
    c.x[1] = 0x2000;
    c.x[2] = 0;
    nxrt::svc_dispatch(&c, 2);
    CHECK_EQ(c.x[0], nxrt::kernel::kOk);
    CHECK_EQ(call(5, dst, src, 0x2000), nxrt::kernel::kInvalidMemoryState);
    c.x[0] = src;
    c.x[1] = 0x1000;
    c.x[2] = 3;
    nxrt::svc_dispatch(&c, 2);
    CHECK_EQ(c.x[0], nxrt::kernel::kInvalidMemoryState);
    c.x[0] = dst;
    c.x[1] = 0x2000;
    c.x[2] = 3;
    nxrt::svc_dispatch(&c, 2);
    CHECK_EQ(c.x[0], nxrt::kernel::kOk);
    CHECK_EQ(mem::vm_query(dst).state, mem::kMemStack);
    CHECK_EQ(*reinterpret_cast<uint64_t*>(dst), 0x1122334455667788ull);
    CHECK_EQ(call(4, dst + 0x10000, src, 0x2000), nxrt::kernel::kInvalidMemoryState);
    CHECK_EQ(call(5, dst + 0x1000, src, 0x1000), nxrt::kernel::kInvalidMemoryState);
    *reinterpret_cast<uint64_t*>(dst + 0x1000) = 42;
    CHECK_EQ(call(5, dst + 0x1000, src + 0x1000, 0x1000), nxrt::kernel::kOk);
    CHECK_EQ(*reinterpret_cast<uint64_t*>(src + 0x1000), uint64_t{42});
    CHECK_EQ(mem::vm_query(src).perm, 0u);
    CHECK_EQ(call(5, dst, src, 0x1000), nxrt::kernel::kOk);
    CHECK_EQ(*reinterpret_cast<uint64_t*>(src), 0x1122334455667788ull);
    CHECK_EQ(mem::vm_query(src).perm, 3u);
    CHECK_EQ(mem::vm_query(dst).state, mem::kMemFree);
    nxrt::svc_memory_reset_for_tests();
    mem::shutdown();
}
