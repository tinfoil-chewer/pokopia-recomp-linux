// SPDX-License-Identifier: GPL-3.0-or-later
#include "svc_test_util.h"
#include "nxrt/config.h"
#include "nxrt/log.h"
#include "nxrt/services_api.h"

#include <algorithm>
#include <utility>

NXTEST_GROUP(applets)

namespace nxrt::services { void am_reset(); }

using namespace nxrt;

namespace {
struct Environment {
    Environment() {
        config_clear();
        ipc::registry_reset();
        kernel::handles_reset();
        CHECK(mem::init());
        services::register_am();
        services::am_reset();
    }
    ~Environment() {
        services::am_reset();
        ipc::registry_reset();
        kernel::handles_reset();
        mem::shutdown();
        config_clear();
    }
};

nxsvc::Session creator() {
    auto root = nxsvc::connect("appletOE");
    auto opened = root.call(0, nxsvc::Args().with_pid().u64(0));
    CHECK(opened.ok());
    auto proxy = root.sub(opened);
    auto made = proxy.call(11);
    CHECK(made.ok());
    return proxy.sub(made);
}

uint8_t* guest_buffer(size_t size) {
    const auto address = mem::alloc_kernel(size);
    CHECK(address != 0);
    return reinterpret_cast<uint8_t*>(address);
}

std::shared_ptr<kernel::KEvent> event(nxsvc::Session& applet, uint32_t command) {
    const auto reply = applet.call(command);
    CHECK(reply.ok() && reply.copy.size() == 1);
    auto result = reply.copy.empty() ? nullptr : kernel::handle_as<kernel::KEvent>(reply.copy[0]);
    CHECK(result && !result->writable);
    return result;
}

nxsvc::Session storage(nxsvc::Session& make, const void* input, size_t size) {
    const auto made = make.call(10, nxsvc::Args().u64(size));
    CHECK(made.ok());
    auto result = make.sub(made);
    const auto opened = result.call(0);
    CHECK(opened.ok());
    auto access = result.sub(opened);
    CHECK(access.call(10, nxsvc::Args().u64(0).buf_a(input, size)).ok());
    return result;
}

struct ErrorLog {
    std::string text;
    LogLevel previous = log_level();
    ErrorLog() {
        log_set_level(LogLevel::Info);
        log_set_sink([](LogLevel, const char* line, void* user) {
            if (std::strstr(line, "am: error applet:"))
                static_cast<ErrorLog*>(user)->text += line;
        }, this);
    }
    ~ErrorLog() {
        log_set_sink(nullptr, nullptr);
        log_set_level(previous);
    }
};
}

NXTEST(noninteractive_start_signals_completion_and_preserves_upstream_results) {
    Environment env;
    auto make = creator();
    REQUIRE(make.valid());
    uint8_t* input = guest_buffer(0x20);
    REQUIRE(input != nullptr);
    for (uint32_t command : {0u, 3u}) {
        for (uint32_t id : {0x100000Eu, 0x100000Du, 0x100000Fu, 0x1000014u, 0x100001Au, 0x1000024u, 0x1030024u}) {
            auto made = make.call(command, nxsvc::Args().u32(id).u32(0));
            REQUIRE(made.ok() && made.move.size() == 1);
            auto applet = make.sub(made);
            auto state = event(applet, 0), output = event(applet, 105), interactive = event(applet, 106);
            REQUIRE(state && output && interactive);
            CHECK(!state->signaled() && !output->signaled() && !interactive->signaled());
            CHECK_EQ(applet.call(1).get<uint8_t>(0), 0u);
            const auto info = applet.call(120);
            CHECK(info.ok());
            CHECK_EQ(info.get<uint32_t>(0), id);
            CHECK_EQ(info.get<uint32_t>(4), 0u);
            for (uint32_t cmd : {50u, 60u, 90u, 150u})
                CHECK(applet.call(cmd, nxsvc::Args().u8(1)).ok());
            const auto exit = applet.call(110);
            CHECK(exit.ok());
            CHECK_EQ(exit.get<uint8_t>(0), 0u);
            CHECK_EQ(applet.call(101).result, services::res(128, 2));
            CHECK_EQ(applet.call(104).result, services::res(128, 2));

            std::memset(input, 0, 0x20);
            auto common = storage(make, input, 0x20);
            CHECK(applet.call(100, nxsvc::Args().hmove(common.handle())).ok());
            const uint32_t synthetic_error = services::res(42, 17);
            std::memcpy(input + 0x10, &synthetic_error, 4);
            auto argument = storage(make, input, 0x20);
            auto argument_open = argument.call(0);
            REQUIRE(argument_open.ok());
            auto argument_access = argument.sub(argument_open);
            CHECK(applet.call(100, nxsvc::Args().hmove(argument.handle())).ok());
            std::memset(input, 0, 0x20);
            CHECK(argument_access.call(10, nxsvc::Args().u64(0).buf_a(input, 0x20)).ok());
            ErrorLog logged;
            CHECK(applet.call(10).ok());
            CHECK(state->signaled());
            CHECK_EQ(applet.call(1).get<uint8_t>(0), 1u);
            CHECK_EQ(applet.call(30).result, id == 0x100000E ? 0u : services::res(128, 22));
            CHECK(!output->signaled() && !interactive->signaled());
            CHECK_EQ(applet.call(101).result, services::res(128, 2));
            CHECK_EQ(applet.call(104).result, services::res(128, 2));
            if (id == 0x100000E) CHECK(logged.text.find("error 2042-0017") != std::string::npos);
            CHECK(applet.call(10).ok());
            CHECK(applet.call(20).ok());
            CHECK(applet.call(25).ok());
            CHECK(state->signaled());
        }
    }
}

NXTEST(exit_paths_complete_but_unsupported_applets_never_publish_objects) {
    Environment env;
    auto make = creator();
    REQUIRE(make.valid());
    config_set("applet", "swkbd_text", "must not enable a host UI");
    for (uint32_t command : {0u, 3u}) {
        for (const auto& request : {std::pair{0x1020011u, 0u}, std::pair{0x1020011u, 1u},
                                   std::pair{0x1000010u, 0u}, std::pair{0x100000Cu, 0u},
                                   std::pair{0x1007FFFu, 0u}, std::pair{0x100000Eu, 1u}}) {
            const auto count = kernel::handle_count();
            auto refused = make.call(command, nxsvc::Args().u32(request.first).u32(request.second));
            CHECK_EQ(refused.result, services::res(128, 712));
            CHECK(refused.copy.empty() && refused.move.empty());
            CHECK_EQ(kernel::handle_count(), count);
            CHECK_EQ(services::swkbdui::pending(nullptr), 0u);
        }
    }
    for (uint32_t exit : {20u, 25u}) {
        auto made = make.call(0, nxsvc::Args().u32(0x1000014).u32(0));
        REQUIRE(made.ok());
        auto applet = make.sub(made);
        auto state = event(applet, 0);
        REQUIRE(state != nullptr);
        CHECK(!state->signaled());
        CHECK(applet.call(exit).ok());
        CHECK(state->signaled());
        CHECK_EQ(applet.call(1).get<uint8_t>(0), 1u);
        CHECK_EQ(applet.call(30).result, services::res(128, 22));
    }
}

NXTEST(truncated_creation_does_not_publish_an_applet) {
    Environment env;
    auto make = creator();
    REQUIRE(make.valid());
    // Domain CMIF carries the exact argument length, excluding HIPC alignment padding.
    REQUIRE(make.to_domain() == 1u);
    auto session = kernel::handle_as<ipc::KSession>(make.handle());
    REQUIRE(session && session->dom);
    for (uint32_t command : {0u, 3u}) {
        const auto handles = kernel::handle_count(), objects = session->dom->objects.size();
        const auto truncated = make.call(command, nxsvc::Args().u32(0x100000E));
        CHECK_EQ(truncated.result, kernel::kInvalidSize);
        CHECK(truncated.copy.empty() && truncated.move.empty() && truncated.objects.empty());
        CHECK_EQ(kernel::handle_count(), handles);
        CHECK_EQ(session->dom->objects.size(), objects);
        const auto valid = make.call(command, nxsvc::Args().u32(0x100000E).u32(0));
        CHECK(valid.ok() && valid.objects.size() == 1);
        CHECK_EQ(session->dom->objects.size(), objects + 1);
    }
}

NXTEST(storage_uses_checked_copies_and_preserves_bytes_on_failed_access) {
    Environment env;
    auto make = creator();
    uint8_t* input = guest_buffer(2 * mem::kPage);
    uint8_t* output = guest_buffer(2 * mem::kPage);
    REQUIRE(make.valid() && input && output);
    std::memset(input, 0xA7, 24);
    auto data = storage(make, input, 24);
    auto opened = data.call(0);
    REQUIRE(opened.ok());
    auto access = data.sub(opened);
    REQUIRE(mem::protect(reinterpret_cast<uint64_t>(input) + mem::kPage, mem::kPage, mem::Prot::None));
    REQUIRE(mem::protect(reinterpret_cast<uint64_t>(output) + mem::kPage, mem::kPage, mem::Prot::None));
    for (const void* invalid : {static_cast<const void*>(nullptr), reinterpret_cast<const void*>(1),
                                static_cast<const void*>(input + mem::kPage - 4)}) {
        CHECK_EQ(access.call(10, nxsvc::Args().u64(0).buf_a(invalid, 24)).result, kernel::kInvalidAddress);
        CHECK(access.call(11, nxsvc::Args().u64(0).buf_b(output, 24)).ok());
        CHECK(std::all_of(output, output + 24, [](uint8_t v) { return v == 0xA7; }));
    }
    std::memset(output + mem::kPage - 4, 0xEE, 4);
    CHECK_EQ(access.call(11, nxsvc::Args().u64(0).buf_b(output + mem::kPage - 4, 24)).result, kernel::kInvalidAddress);
    CHECK(std::all_of(output + mem::kPage - 4, output + mem::kPage, [](uint8_t v) { return v == 0xEE; }));
    REQUIRE(mem::protect(reinterpret_cast<uint64_t>(output), mem::kPage, mem::Prot::R));
    CHECK_EQ(access.call(11, nxsvc::Args().u64(0).buf_b(output, 24)).result, kernel::kInvalidAddress);
    CHECK_EQ(access.call(10, nxsvc::Args().u64(1).buf_a(input, 24)).result, services::res(128, 503));
}

NXTEST(transfer_storage_copies_owned_input_and_rejects_missing_or_inaccessible_sources) {
    Environment env;
    auto make = creator();
    uint8_t* input = guest_buffer(mem::kPage);
    uint8_t* output = guest_buffer(mem::kPage);
    REQUIRE(make.valid() && input && output);
    auto memory = std::make_shared<kernel::KTransferMemory>();
    memory->addr = reinterpret_cast<uint64_t>(input);
    memory->size = mem::kPage;
    const auto handle = kernel::handle_add(memory);
    REQUIRE(handle != 0);
    for (uint32_t command : {11u, 12u}) {
        std::memset(input, 0xA7, 24);
        auto args = command == 11 ? nxsvc::Args().u64(0).u64(24) : nxsvc::Args().u64(24);
        const auto count = kernel::handle_count();
        auto missing = make.call(command, args);
        CHECK_EQ(missing.result, services::res(128, 511));
        CHECK(missing.move.empty());
        CHECK_EQ(kernel::handle_count(), count);
        args.hcopy(handle);
        auto made = make.call(command, args);
        REQUIRE(made.ok());
        auto data = make.sub(made);
        auto opened = data.call(0);
        REQUIRE(opened.ok());
        auto access = data.sub(opened);
        std::memset(input, 0, 24);
        REQUIRE(mem::protect(memory->addr, mem::kPage, mem::Prot::None));
        CHECK(access.call(11, nxsvc::Args().u64(0).buf_b(output, 24)).ok());
        CHECK(std::all_of(output, output + 24, [](uint8_t v) { return v == 0xA7; }));
        const auto before_failure = kernel::handle_count();
        auto unreadable = make.call(command, args);
        CHECK_EQ(unreadable.result, services::res(128, 511));
        CHECK(unreadable.move.empty());
        CHECK_EQ(kernel::handle_count(), before_failure);
        REQUIRE(mem::protect(memory->addr, mem::kPage, mem::Prot::RW));
    }
}
