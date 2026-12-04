// SPDX-License-Identifier: GPL-3.0-or-later
// Public upstream IPC answers through sm:/HIPC, production handles and shared memory.
#include "svc_test_util.h"
#include "nxrt/config.h"
#include "nxrt/services_api.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <future>
#include <iterator>
#include <thread>
#include <unistd.h>
#include <zlib.h>

NXTEST_GROUP(services)

using namespace nxrt;

namespace {
struct Environment {
    Environment() {
        config_clear();
        ipc::registry_reset();
        kernel::handles_reset();
        CHECK(mem::init());
        services::register_misc();
        services::misc_reset();
    }
    ~Environment() {
        ipc::registry_reset();
        kernel::handles_reset();
        services::pl_reset();
        mem::shutdown();
        config_clear();
    }
};

struct Directory {
    std::filesystem::path path;
    Directory() {
        auto pattern = (std::filesystem::current_path() / "services-test-XXXXXX").string();
        const char* made = mkdtemp(pattern.data());
        CHECK(made != nullptr);
        if (made) path = made;
    }
    ~Directory() {
        if (!path.empty()) {
            std::error_code error;
            std::filesystem::remove_all(path, error);
            CHECK(!error);
        }
    }
};

uint8_t* guest_buffer(size_t size) {
    const uint64_t address = mem::alloc_kernel(size);
    CHECK(address != 0);
    return reinterpret_cast<uint8_t*>(address);
}

bool event_signaled(const nxsvc::Reply& reply) {
    CHECK(reply.ok());
    CHECK_EQ(reply.copy.size(), 1u);
    if (reply.copy.size() != 1) return false;
    auto event = kernel::handle_as<kernel::KEvent>(reply.copy[0]);
    CHECK(event != nullptr);
    return event && event->state->signaled.load();
}

uint32_t be32(const uint8_t* p) {
    return uint32_t(p[0]) << 24 | uint32_t(p[1]) << 16 | uint32_t(p[2]) << 8 | uint32_t(p[3]);
}

std::vector<uint8_t> read_file(const std::filesystem::path& path) {
    std::ifstream input(path, std::ios::binary);
    CHECK(input.good());
    return {std::istreambuf_iterator<char>(input), std::istreambuf_iterator<char>()};
}
} // namespace

NXTEST(misc_does_not_replace_explicit_platform_providers) {
    Environment env;
    for (const char* name : {"csrng", "aoc:u", "ectx:aw"}) {
        auto provider = std::make_shared<ipc::Service>(name);
        ipc::register_service(name, [provider] { return provider; });
        services::register_misc();
        CHECK(ipc::make_service(name) == provider);
    }
    auto ro = nxsvc::connect("ldr:ro");
    REQUIRE(ro.valid());
    CHECK(ro.call(4, nxsvc::Args().with_pid().u64(0)).ok());
    CHECK_EQ(ro.call(0).result, 0x80816u);
    CHECK_EQ(ro.call(999).result, kernel::kStubService);
}

NXTEST(streamplay_host_setup_preserves_offline_answers) {
    Environment env;
    auto factory = nxsvc::connect("stpl:u");
    REQUIRE(factory.valid());
    auto created = factory.call(0);
    REQUIRE(created.ok());
    auto user = factory.sub(created);
    REQUIRE(user.valid());
    for (uint8_t type : {uint8_t{0}, uint8_t{1}}) {
        const auto args = nxsvc::Args().u8(type).u8(2).pad(2).u32(3).with_pid();
        auto required = user.call(1, args);
        REQUIRE(required.ok());
        CHECK_EQ(required.get<uint32_t>(0), type == 0 ? 0xA000u : 0x3000u);
        auto parts = user.call(9, args);
        REQUIRE(parts.ok());
        for (size_t i = 0; i < 4; ++i) CHECK_EQ(parts.get<uint64_t>(i * 8), 0x1000u);
        CHECK(user.call(2, args).ok());
        auto stored_type = user.call(502);
        auto stored_mode = user.call(503);
        CHECK(stored_type.ok() && stored_mode.ok());
        CHECK_EQ(stored_type.get<uint8_t>(0), type);
        CHECK_EQ(stored_mode.get<uint8_t>(0), 2u);
        CHECK(!event_signaled(user.call(7)));
        auto connection = user.call(8);
        CHECK(connection.ok());
        CHECK_EQ(connection.get<uint64_t>(0), 0u);
        auto matchmaking = user.call(504, nxsvc::Args().pad(32));
        REQUIRE(matchmaking.ok() && matchmaking.out.size() >= 0x80);
        CHECK(std::all_of(matchmaking.out.begin(), matchmaking.out.begin() + 0x80, [](uint8_t v) { return v == 0; }));
        for (uint32_t cmd : {25u, 27u, 505u, 506u, 507u, 509u, 510u, 5u, 3u})
            CHECK(user.call(cmd).ok());
    }
    auto shared = user.call(300);
    REQUIRE(shared.ok() && shared.copy.size() == 1);
    CHECK_EQ(shared.get<uint64_t>(0), 0x84000u);
    CHECK_EQ(shared.get<uint64_t>(8), 0u);
    auto object = kernel::handle_as<kernel::KSharedMemory>(shared.copy[0]);
    REQUIRE(object != nullptr);
    CHECK_EQ(object->size, 0x84000u);
    const auto* bytes = reinterpret_cast<const uint8_t*>(object->host);
    REQUIRE(bytes != nullptr);
    CHECK(std::all_of(bytes, bytes + object->size, [](uint8_t v) { return v == 0; }));
    for (uint32_t cmd : {4u, 500u, 501u, 999u}) {
        auto unsupported = user.call(cmd);
        CHECK_EQ(unsupported.result, kernel::kStubService);
        CHECK(unsupported.copy.empty() && unsupported.move.empty());
    }
}

NXTEST(streamplay_selective_reservation_preserves_upstream_rules_and_child_lifetime) {
    Environment env;
    ipc::registry_reset();
    auto bcat = std::make_shared<ipc::Service>("bcat:u");
    ipc::register_service("bcat:u", [bcat] { return bcat; });
    services::register_streamplay_service();
    CHECK(ipc::make_service("bcat:u") == bcat);
    for (const char* name : {"stpl:s", "stpl:a", "hwopus", "caps:u", "ssl", "nifm:u", "sfdnsres"})
        CHECK(!ipc::has_service(name));
    const auto handles = kernel::handle_count();
    auto factory = nxsvc::connect("stpl:u");
    REQUIRE(factory.valid());
    const auto created = factory.call(0, nxsvc::Args().u32(0x12));
    REQUIRE(created.ok() && created.move.size() == 1u);
    CHECK(created.copy.empty() && created.objects.empty());
    auto user = factory.sub(created);
    std::weak_ptr<ipc::Service> child;
    {
        const auto session = kernel::handle_as<ipc::KSession>(user.handle());
        REQUIRE(session);
        child = session->svc;
    }
    factory.close();
    struct Query { uint8_t type, mode; uint32_t guests, expected; };
    const Query queries[] = {
        {0, 0, 0, 0x1000}, {0, 0, 1, 0x4000}, {0, 255, 1, 0x4000},
        {0, 2, 3, 0xA000}, {0, 2, UINT32_MAX, 0xA000},
        {1, 0, 0, 0}, {1, 2, 1, 0x1000}, {1, 2, 4, 0x3000},
        {255, 0, 2, 0x7000},
    };
    for (const auto& query : queries) {
        const auto reply = user.call(1, nxsvc::Args().u8(query.type).u8(query.mode).pad(2).u32(query.guests));
        REQUIRE(reply.ok() && reply.out.size() >= sizeof(uint32_t));
        CHECK_EQ(reply.get<uint32_t>(0), query.expected);
        CHECK(reply.copy.empty() && reply.move.empty() && reply.objects.empty());
        CHECK_EQ(kernel::handle_count(), handles + 1);
    }
    user.close();
    CHECK(child.expired());
    CHECK_EQ(kernel::handle_count(), handles);
}

NXTEST(streamplay_idle_hid_owns_zero_memory_and_reports_handle_exhaustion) {
    Environment env;
    ipc::registry_reset();
    services::register_streamplay_service();
    const auto handles = kernel::handle_count();
    auto factory = nxsvc::connect("stpl:u");
    REQUIRE(factory.valid());
    auto user = factory.sub(factory.call(0, nxsvc::Args().u32(0x12)));
    REQUIRE(user.valid());
    factory.close();
    const auto first = user.call(300);
    const auto second = user.call(300);
    REQUIRE(first.ok() && second.ok() && first.copy.size() == 1u && second.copy.size() == 1u);
    for (const auto* reply : {&first, &second}) {
        CHECK(reply->move.empty() && reply->objects.empty());
        CHECK_EQ(reply->get<uint64_t>(0), 0x84000u);
        CHECK_EQ(reply->get<uint64_t>(8), 0u);
        const auto object = kernel::handle_as<kernel::KSharedMemory>(reply->copy[0]);
        REQUIRE(object && object->size == 0x84000u);
        CHECK_EQ(object->remote_perm, 3u);
        REQUIRE(mem::is_mapped(object->host, object->size));
        const auto* bytes = reinterpret_cast<const uint8_t*>(object->host);
        CHECK(std::all_of(bytes, bytes + object->size, [](uint8_t v) { return v == 0; }));
    }
    auto first_object = kernel::handle_as<kernel::KSharedMemory>(first.copy[0]);
    const auto second_object = kernel::handle_as<kernel::KSharedMemory>(second.copy[0]);
    REQUIRE(first_object && second_object);
    CHECK(first_object != second_object && first_object->host != second_object->host);
    std::weak_ptr<kernel::KSharedMemory> released = first_object;
    first_object.reset();
    kernel::handle_close(first.copy[0]);
    CHECK(released.expired());

    auto filler = std::make_shared<kernel::KEvent>();
    std::vector<uint32_t> occupied;
    while (const auto handle = kernel::handle_add(filler)) occupied.push_back(handle);
    REQUIRE(!occupied.empty());
    const auto refused = user.call(300);
    CHECK_EQ(refused.result, kernel::kOutOfHandles);
    CHECK(refused.copy.empty() && refused.move.empty() && refused.objects.empty());
    CHECK_EQ(refused.get<uint64_t>(0), 0u);
    kernel::handle_close(occupied.back());
    occupied.pop_back();
    const auto recovered = user.call(300);
    REQUIRE(recovered.ok() && recovered.copy.size() == 1u && recovered.copy[0] != 0);
    kernel::handle_close(recovered.copy[0]);
    for (uint32_t handle : occupied) kernel::handle_close(handle);
    user.close();
    CHECK(kernel::handle_as<kernel::KSharedMemory>(second.copy[0]) == second_object);
    kernel::handle_close(second.copy[0]);
    CHECK_EQ(kernel::handle_count(), handles);
}

NXTEST(streamplay_selective_rejects_malformed_and_unavailable_operations) {
    Environment env;
    ipc::registry_reset();
    services::register_streamplay_service();
    auto factory = nxsvc::connect("stpl:u");
    REQUIRE(factory.valid());
    REQUIRE(factory.to_domain() == 1u);
    const auto short_factory = factory.call(0, nxsvc::Args().u8(0x12));
    CHECK_EQ(short_factory.result, kernel::kInvalidSize);
    CHECK(short_factory.copy.empty() && short_factory.move.empty() && short_factory.objects.empty());
    const auto created = factory.call(0, nxsvc::Args().u32(0x12));
    REQUIRE(created.ok() && created.objects.size() == 1u);
    const auto id = created.objects[0];
    const auto short_query = factory.call(1, nxsvc::Args().u32(0), id);
    CHECK_EQ(short_query.result, kernel::kInvalidSize);
    CHECK(short_query.copy.empty() && short_query.move.empty() && short_query.objects.empty());
    const auto handles = kernel::handle_count();
    struct BadRequest { uint32_t command, object; nxsvc::Args args; };
    const BadRequest malformed[] = {
        {0, 1, nxsvc::Args().u32(0x12).with_pid()},
        {1, id, nxsvc::Args().u8(0).u8(0).pad(2).u32(1).buf_a(nullptr, 8)},
        {300, id, nxsvc::Args().hcopy(factory.handle())},
    };
    for (const auto& request : malformed) {
        const auto reply = factory.call(request.command, request.args, request.object);
        CHECK_EQ(reply.result, kernel::kInvalidCombination);
        CHECK(reply.copy.empty() && reply.move.empty() && reply.objects.empty());
        CHECK_EQ(kernel::handle_count(), handles);
    }
    for (uint32_t command : {2u, 4u, 7u, 8u, 9u, 505u, 999u}) {
        const auto reply = factory.call(command, {}, id);
        CHECK_EQ(reply.result, kernel::kStubService);
        CHECK(reply.copy.empty() && reply.move.empty() && reply.objects.empty());
    }
}

NXTEST(account_existence_reports_only_configured_launch_user_without_other_account_apis) {
    Environment env;
    ipc::registry_reset();
    services::register_account_service();
    CHECK(!ipc::has_service("acc:u1"));
    const auto& user = services::profile();
    const auto unpublished = [](const auto& reply) {
        return std::all_of(reply.out.begin(), reply.out.end(), [](uint8_t v) { return v == 0; }) && reply.copy.empty() &&
               reply.move.empty() && reply.objects.empty();
    };
    auto account = nxsvc::connect("acc:u0");
    REQUIRE(account.valid());
    const auto handles = kernel::handle_count();
    const auto launch = nxsvc::Args().u64(user.user_uid_hi).u64(user.user_uid_lo);
    const auto early = account.call(1, launch);
    CHECK_EQ(early.result, kernel::kInvalidState);
    CHECK(unpublished(early));
    REQUIRE(account.call(160, nxsvc::Args().with_pid().u64(0)).ok());

    struct Query { uint64_t hi, lo; uint8_t exists; };
    const Query queries[] = {
        {user.user_uid_hi, user.user_uid_lo, 1},
        {0, 0, 0},
        {user.user_uid_hi ^ 1, user.user_uid_lo, 0},
        {user.user_uid_hi, user.user_uid_lo ^ 1, 0},
        {user.user_uid_lo, user.user_uid_hi, 0},
    };
    REQUIRE(user.user_uid_hi != user.user_uid_lo);
    for (const auto& query : queries) {
        const auto reply = account.call(1, nxsvc::Args().u64(query.hi).u64(query.lo));
        REQUIRE(reply.ok() && !reply.out.empty());
        CHECK_EQ(reply.get<uint8_t>(0), query.exists);
        CHECK(reply.copy.empty() && reply.move.empty() && reply.objects.empty());
        CHECK_EQ(kernel::handle_count(), handles);
    }

    const nxsvc::Args malformed[] = {
        nxsvc::Args().u64(user.user_uid_hi).u64(user.user_uid_lo).with_pid(),
        nxsvc::Args().u64(user.user_uid_hi).u64(user.user_uid_lo).buf_a(nullptr, 16),
        nxsvc::Args().u64(user.user_uid_hi).u64(user.user_uid_lo).hcopy(account.handle()),
    };
    for (const auto& args : malformed) {
        const auto reply = account.call(1, args);
        CHECK_EQ(reply.result, kernel::kInvalidCombination);
        CHECK(unpublished(reply));
    }
    for (uint32_t command : {0u, 2u, 3u, 4u, 50u, 51u, 52u, 110u, 111u, 130u, 131u, 141u}) {
        const auto reply = account.call(command, launch);
        CHECK_EQ(reply.result, kernel::kStubService);
        CHECK(unpublished(reply));
    }
    CHECK_EQ(kernel::handle_count(), handles);

    auto domain = nxsvc::connect("acc:u0");
    REQUIRE(domain.valid() && domain.to_domain() == 1u);
    const auto truncated = domain.call(1, nxsvc::Args().u64(user.user_uid_hi));
    CHECK_EQ(truncated.result, kernel::kInvalidSize);
    CHECK(unpublished(truncated));
    const auto shared = domain.call(1, launch);
    REQUIRE(shared.ok() && !shared.out.empty());
    CHECK_EQ(shared.get<uint8_t>(0), 1u);
}

namespace {
// The configured title/user the opt-in save namespace binds to, restored to the defaults afterwards.
struct SaveProfile {
    explicit SaveProfile(const char* program_id = "0x0100000000a5a000") {
        config_set("title", "program_id", program_id);
        config_set("title", "account_save_size", "0x100000");
        config_set("title", "account_save_journal", "0x100000");
        services::profile_reload();
    }
    ~SaveProfile() {
        config_clear();
        services::profile_reload();
    }
};

const uint8_t* guest_text(const char* text) {
    const size_t size = std::strlen(text) + 1;
    auto* p = guest_buffer(size);
    std::memcpy(p, text, size);
    return p;
}

nxsvc::Args save_attr(uint8_t space, uint64_t program_id, uint64_t uid_hi, uint64_t uid_lo, uint8_t type,
                      uint64_t system_id = 0, uint8_t rank = 0, uint16_t index = 0) {
    return nxsvc::Args().u8(space).pad(7).u64(program_id).u64(uid_hi).u64(uid_lo).u64(system_id).u8(type).u8(rank).u16(index)
        .pad(0x1C);
}

bool unpublished_reply(const nxsvc::Reply& reply) {
    return std::all_of(reply.out.begin(), reply.out.end(), [](uint8_t v) { return v == 0; }) && reply.copy.empty() &&
           reply.move.empty() && reply.objects.empty();
}

// fsp-srv OpenSaveDataFileSystem for the configured user's account save of the current program.
nxsvc::Session mount_account_save(nxsvc::Session& fsp) {
    const auto& user = services::profile();
    const auto reply = fsp.call(51, save_attr(1, 0, user.user_uid_hi, user.user_uid_lo, 1));
    CHECK(reply.ok());
    CHECK_EQ(reply.move.size(), 1u);
    return fsp.sub(reply);
}

nxsvc::Session application_functions() {
    auto oe = nxsvc::connect("appletOE");
    CHECK(oe.valid());
    const auto proxy_reply = oe.call(0, nxsvc::Args().with_pid().u64(0));
    CHECK(proxy_reply.ok());
    auto proxy = oe.sub(proxy_reply);
    const auto functions = proxy.call(20);
    CHECK(functions.ok());
    return proxy.sub(functions);
}

uint32_t save_write(nxsvc::Session& filesystem, const char* path, const std::string& bytes) {
    auto created = filesystem.call(0, nxsvc::Args().u32(0).pad(4).i64(static_cast<int64_t>(bytes.size())).buf_x(guest_text(path), std::strlen(path) + 1));
    if (!created.ok()) return created.result;
    const auto opened = filesystem.call(8, nxsvc::Args().u32(3).buf_x(guest_text(path), std::strlen(path) + 1));
    if (!opened.ok()) return opened.result;
    auto file = filesystem.sub(opened);
    auto* data = guest_buffer(bytes.size());
    std::memcpy(data, bytes.data(), bytes.size());
    return file.call(1, nxsvc::Args().u32(0).pad(4).i64(0).u64(bytes.size()).buf_a(data, bytes.size())).result;
}

std::string save_read(nxsvc::Session& filesystem, const char* path) {
    const auto opened = filesystem.call(8, nxsvc::Args().u32(1).buf_x(guest_text(path), std::strlen(path) + 1));
    if (!opened.ok()) return "<missing>";
    auto file = filesystem.sub(opened);
    auto* out = guest_buffer(64);
    const auto read = file.call(0, nxsvc::Args().u32(0).pad(4).i64(0).u64(64).buf_b(out, 64));
    CHECK(read.ok());
    return std::string(reinterpret_cast<const char*>(out), read.get<uint64_t>(0));
}
} // namespace

NXTEST(save_namespace_default_registrations_keep_no_save_access) {
    Environment env;
    SaveProfile title;
    Directory romfs;
    { std::ofstream(romfs.path / "payload.bin") << "romfs"; }
    ipc::registry_reset();
    services::register_am();
    REQUIRE(services::register_romfs_service(romfs.path.string()));
    const auto& user = services::profile();
    auto functions = application_functions();
    const auto ensure = functions.call(20, nxsvc::Args().u64(user.user_uid_hi).u64(user.user_uid_lo));
    CHECK_EQ(ensure.result, kernel::kNotImplemented);
    CHECK(unpublished_reply(ensure));
    auto fsp = nxsvc::connect("fsp-srv");
    REQUIRE(fsp.valid());
    REQUIRE(fsp.call(1, nxsvc::Args().with_pid().u64(0)).ok());
    const auto mount = fsp.call(51, save_attr(1, 0, user.user_uid_hi, user.user_uid_lo, 1));
    CHECK_EQ(mount.result, kernel::kStubService);
    CHECK(unpublished_reply(mount));
}

NXTEST(save_namespace_ensure_mount_commit_and_explicit_reopen_persist_only_committed_state) {
    Environment env;
    SaveProfile title;
    Directory base, romfs;
    { std::ofstream(romfs.path / "payload.bin") << "romfs"; }
    const auto root = (base.path / "fresh-namespace").string();
    std::string error;
    auto saves = services::open_save_namespace(root, services::SaveNamespaceMode::CreateNew, &error);
    REQUIRE(saves != nullptr);
    CHECK(error.empty());
    CHECK(!services::open_save_namespace(root, services::SaveNamespaceMode::CreateNew, &error));
    CHECK(error.find("occupied") != std::string::npos);
    CHECK(!services::open_save_namespace(root, services::SaveNamespaceMode::ReopenSelected, &error));
    CHECK(error.find("in use") != std::string::npos);

    ipc::registry_reset();
    services::register_am(saves);
    REQUIRE(services::register_romfs_service(romfs.path.string(), saves));
    const auto& user = services::profile();
    auto fsp = nxsvc::connect("fsp-srv");
    REQUIRE(fsp.valid());
    const auto early = fsp.call(51, save_attr(1, 0, user.user_uid_hi, user.user_uid_lo, 1));
    CHECK_EQ(early.result, 0x2EE202u);   // before SetCurrentProcess
    REQUIRE(fsp.call(1, nxsvc::Args().with_pid().u64(0)).ok());
    // Mount refuses until EnsureSaveData genuinely created the save (no auto-create on open).
    const auto before = fsp.call(51, save_attr(1, 0, user.user_uid_hi, user.user_uid_lo, 1));
    CHECK_EQ(before.result, 0x7D402u);
    CHECK(unpublished_reply(before));

    auto functions = application_functions();
    for (const auto& [hi, lo] : {std::pair{uint64_t{0}, uint64_t{0}}, std::pair{user.user_uid_hi ^ 1, user.user_uid_lo}}) {
        const auto other = functions.call(20, nxsvc::Args().u64(hi).u64(lo));
        CHECK_EQ(other.result, 0x2EE202u);
        CHECK(unpublished_reply(other));
    }
    CHECK_EQ(functions.call(20, nxsvc::Args().u64(user.user_uid_hi).u64(user.user_uid_lo).with_pid()).result,
             kernel::kInvalidCombination);
    size_t entries = 0;
    for (const auto& entry : std::filesystem::directory_iterator(root)) { (void)entry; ++entries; }
    CHECK_EQ(entries, 2u);   // lock and metadata only: refused requests created nothing
    for (int pass = 0; pass < 2; ++pass) {   // creation, then the existing save
        const auto ensure = functions.call(20, nxsvc::Args().u64(user.user_uid_hi).u64(user.user_uid_lo));
        REQUIRE(ensure.ok());
        CHECK_EQ(ensure.get<uint64_t>(0), 0u);
    }

    for (const auto& [args, result] : {
             std::pair{save_attr(1, 0, user.user_uid_hi, user.user_uid_lo ^ 1, 1), 0x7D402u},
             std::pair{save_attr(1, 0x0100000000b5b000ull, user.user_uid_hi, user.user_uid_lo, 1), 0x7D402u},
             std::pair{save_attr(1, 0, user.user_uid_hi, user.user_uid_lo, 1, 0x8000000000000001ull), 0x7D402u},
             std::pair{save_attr(1, 0, user.user_uid_hi, user.user_uid_lo, 1, 0, 1), 0x7D402u},
             std::pair{save_attr(1, 0, user.user_uid_hi, user.user_uid_lo, 1, 0, 0, 1), 0x7D402u},
             std::pair{save_attr(1, 0, user.user_uid_hi, user.user_uid_lo, 3), 0x177202u},
             std::pair{save_attr(0, 0, user.user_uid_hi, user.user_uid_lo, 1), 0x177202u},
             std::pair{save_attr(3, 0, user.user_uid_hi, user.user_uid_lo, 1), 0x177202u},
             std::pair{save_attr(100, 0, user.user_uid_hi, user.user_uid_lo, 1), 0x177202u},
             std::pair{save_attr(2, 0, user.user_uid_hi, user.user_uid_lo, 1), 0xFA202u},
             std::pair{save_attr(4, 0, user.user_uid_hi, user.user_uid_lo, 1), 0xFA202u},
             std::pair{save_attr(1, 0, user.user_uid_hi, user.user_uid_lo, 1).with_pid(), 0x2EE202u}}) {
        const auto refused = fsp.call(51, args);
        CHECK_EQ(refused.result, result);
        CHECK(unpublished_reply(refused));
    }
    {
        auto filesystem = mount_account_save(fsp);
        REQUIRE(filesystem.valid());
        CHECK_EQ(save_write(filesystem, "/kept", "committed"), 0u);
        CHECK(filesystem.call(10, nxsvc::Args().buf_x(guest_text("/"), 2)).ok());
        CHECK_EQ(save_write(filesystem, "/staged", "uncommitted"), 0u);
        // A second mount shares the live save, as upstream's open volume does.
        auto shared = mount_account_save(fsp);
        CHECK_EQ(save_read(shared, "/staged"), "uncommitted");
        const auto ensure_live = [&] { return functions.call(20, nxsvc::Args().u64(user.user_uid_hi).u64(user.user_uid_lo)); };
        CHECK(ensure_live().ok());   // live uncommitted changes are still a valid save
        // A leftover pending bundle (what a failed publication can leave) fails Commit and is never success-shaped.
        std::string pending = "account-";
        for (const auto word : {user.user_uid_hi, user.user_uid_lo})
            for (int i = 0; i < 8; ++i) {
                char byte[3];
                std::snprintf(byte, sizeof byte, "%02x", static_cast<unsigned>((word >> (8 * i)) & 0xFF));
                pending += byte;
            }
        const auto leftover = std::filesystem::path(root) / (pending + ".pending");
        { std::ofstream(leftover) << "partial"; }
        std::filesystem::permissions(leftover, std::filesystem::perms::owner_read | std::filesystem::perms::owner_write);
        CHECK_EQ(filesystem.call(10, nxsvc::Args().buf_x(guest_text("/"), 2)).result, 0x3E802u);
        const auto unsafe = ensure_live();
        CHECK_EQ(unsafe.result, 0x3E802u);
        CHECK(unpublished_reply(unsafe));
        std::filesystem::remove(leftover);
        CHECK(ensure_live().ok());
        CHECK_EQ(save_read(shared, "/staged"), "uncommitted");
    }
    {   // The last close discarded the uncommitted file.
        auto filesystem = mount_account_save(fsp);
        CHECK_EQ(save_read(filesystem, "/kept"), "committed");
        CHECK_EQ(save_read(filesystem, "/staged"), "<missing>");
        CHECK_EQ(save_write(filesystem, "/staged", "abandoned"), 0u);
        ipc::registry_reset();
        saves.reset();
        // An open save keeps the namespace locked after its registrations are gone.
        CHECK(!services::open_save_namespace(root, services::SaveNamespaceMode::ReopenSelected, &error));
        CHECK(error.find("in use") != std::string::npos);
    }
    fsp.close();
    functions.close();

    saves = services::open_save_namespace(root, services::SaveNamespaceMode::ReopenSelected, &error);
    REQUIRE(saves != nullptr);
    services::register_am(saves);
    REQUIRE(services::register_romfs_service(romfs.path.string(), saves));
    auto again = nxsvc::connect("fsp-srv");
    REQUIRE(again.valid());
    REQUIRE(again.call(1, nxsvc::Args().with_pid().u64(0)).ok());
    auto reopened = mount_account_save(again);
    CHECK_EQ(save_read(reopened, "/kept"), "committed");
    CHECK_EQ(save_read(reopened, "/staged"), "<missing>");
}

NXTEST(save_namespace_refuses_unselected_unsafe_or_foreign_roots) {
    Environment env;
    std::string error;
    Directory base;
    const auto open = [&](const std::filesystem::path& path, services::SaveNamespaceMode mode) {
        return services::open_save_namespace(path.string(), mode, &error) != nullptr;
    };
    const auto create = services::SaveNamespaceMode::CreateNew;
    const auto reopen = services::SaveNamespaceMode::ReopenSelected;
    {
        SaveProfile title;
        CHECK(!services::open_save_namespace("relative/save", create, &error));
        CHECK(!open(base.path / "missing" / "save", create));
        CHECK(!std::filesystem::exists(base.path / "missing"));
        std::filesystem::create_directory_symlink(base.path, base.path / "link");
        CHECK(!open(base.path / "link" / "save", create));
        CHECK(!std::filesystem::exists(base.path / "save"));
        CHECK(!open(base.path / "absent", reopen));
        CHECK(!std::filesystem::exists(base.path / "absent"));
        std::filesystem::create_directory(base.path / "occupied");
        CHECK(!open(base.path / "occupied", create));
        CHECK(!open(base.path / "occupied", reopen));   // not created by this API

        const auto real = base.path / "real";
        REQUIRE(open(real, create));
        std::filesystem::create_directory_symlink(real, base.path / "alias");
        CHECK(!open(base.path / "alias", reopen));
        std::filesystem::permissions(real, std::filesystem::perms::group_read | std::filesystem::perms::group_exec,
                                     std::filesystem::perm_options::add);
        CHECK(!open(real, reopen));
        std::filesystem::permissions(real, std::filesystem::perms::owner_all);
        { std::ofstream(real / "imported.bin") << "unknown"; }
        CHECK(!open(real, reopen));
        CHECK(error.find("unknown, unsafe") != std::string::npos);
        std::filesystem::remove(real / "imported.bin");
        const auto meta = real / "nxrt-save-v1.meta";
        const auto original = read_file(meta);
        { std::ofstream(meta, std::ios::app) << " "; }
        CHECK(!open(real, reopen));
        CHECK(error.find("malformed") != std::string::npos);
        { std::ofstream(meta, std::ios::trunc).write(reinterpret_cast<const char*>(original.data()), original.size()); }
        REQUIRE(open(real, reopen));
    }
    SaveProfile other_title("0x0100000000b5b000");
    CHECK(!open(base.path / "real", reopen));
    CHECK(error.find("another title or user") != std::string::npos);
    config_set("title", "account_save_size", "0");
    services::profile_reload();
    CHECK(!open(base.path / "zero", create));
    CHECK(!std::filesystem::exists(base.path / "zero"));
}

NXTEST(misc_empty_databases_no_devices_and_backup_settings) {
    Environment env;
    auto mii = nxsvc::connect("mii:u");
    REQUIRE(mii.valid());
    auto opened = mii.call(0, nxsvc::Args().u32(0));
    REQUIRE(opened.ok());
    auto database = mii.sub(opened);
    REQUIRE(database.valid());
    auto count = database.call(2, nxsvc::Args().u32(0));
    CHECK(count.ok());
    CHECK_EQ(count.get<uint32_t>(0), 0u);
    CHECK_EQ(database.call(7, nxsvc::Args().u32(6)).result, services::res(126, 1));
    auto defaults = database.call(7, nxsvc::Args().u32(0));
    REQUIRE(defaults.ok() && defaults.out.size() >= 0x58);
    CHECK(std::all_of(defaults.out.begin(), defaults.out.begin() + 0x58, [](uint8_t v) { return v == 0; }));
    uint8_t* buffer = guest_buffer(0x60);
    REQUIRE(buffer != nullptr);
    for (bool nfp : {false, true}) {
        auto manager = nxsvc::connect(nfp ? "nfp:user" : "nfc:user");
        REQUIRE(manager.valid());
        auto child = manager.call(0);
        REQUIRE(child.ok());
        auto user = manager.sub(child);
        REQUIRE(user.valid());
        const uint32_t state = nfp ? 19 : 402;
        auto initial = user.call(state);
        CHECK(initial.ok());
        CHECK_EQ(initial.get<uint32_t>(0), 0u);
        CHECK(user.call(nfp ? 0 : 400).ok());
        auto initialized = user.call(state);
        CHECK(initialized.ok());
        CHECK_EQ(initialized.get<uint32_t>(0), nfp ? 1u : 0u);
        std::memset(buffer, 0xEE, 0x60);
        auto devices = user.call(nfp ? 2 : 404, nxsvc::Args().buf_b(buffer, 0x60));
        CHECK(devices.ok());
        CHECK_EQ(devices.get<uint32_t>(0), 0u);
        CHECK(std::all_of(buffer, buffer + 0x60, [](uint8_t v) { return v == 0; }));
        CHECK_EQ(user.call(nfp ? 3 : 408, nxsvc::Args().u64(0)).result, services::res(nfp ? 115 : 127, 64));
        CHECK(!event_signaled(user.call(nfp ? 23 : 407)));
        CHECK(user.call(nfp ? 1 : 401).ok());
        auto finalized = user.call(state);
        CHECK(finalized.ok());
        CHECK_EQ(finalized.get<uint32_t>(0), 0u);
    }
    auto album = nxsvc::connect("caps:u");
    REQUIRE(album.valid());
    auto list = album.call(142, nxsvc::Args().buf_b(buffer, 0x60));
    CHECK(list.ok());
    CHECK_EQ(list.get<uint64_t>(0), 0u);
    auto backup = nxsvc::connect("olsc:u");
    REQUIRE(backup.valid());
    const auto uid = nxsvc::Args().u64(1).u64(2);
    CHECK_EQ(backup.call(13, uid).result, services::res(179, 101));
    CHECK(backup.call(0).ok());
    CHECK_EQ(backup.call(13, nxsvc::Args().u64(0).u64(0)).result, services::res(179, 100));
    CHECK_EQ(backup.call(13, uid).get<uint8_t>(0), 2u);
    CHECK(backup.call(14, nxsvc::Args().u64(1).u64(1).u64(2)).ok());
    CHECK_EQ(backup.call(13, uid).get<uint8_t>(0), 1u);
}

NXTEST(network_registration_keeps_upstream_offline_friend_and_ssl_objects) {
    Environment env;
    services::network_reset();
    services::register_network();
    auto factory = nxsvc::connect("friend:u");
    REQUIRE(factory.valid());
    auto made = factory.call(0);
    REQUIRE(made.ok());
    auto friends = factory.sub(made);
    REQUIRE(friends.valid());
    auto list = friends.call(10100);
    CHECK(list.ok());
    CHECK_EQ(list.get<uint32_t>(0), 0u);
    CHECK_EQ(friends.call(10120).get<uint8_t>(0), 1u);
    CHECK(event_signaled(friends.call(0)));
    auto notify = factory.call(1);
    REQUIRE(notify.ok());
    auto notifications = factory.sub(notify);
    REQUIRE(notifications.valid());
    CHECK(!event_signaled(notifications.call(0)));
    auto ssl = nxsvc::connect("ssl:s");
    REQUIRE(ssl.valid());
    CHECK(ssl.call(5, nxsvc::Args().u32(1)).ok());
    auto context = ssl.call(0, nxsvc::Args().u32(0).align(8).u64(0).with_pid());
    REQUIRE(context.ok() && context.move.size() == 1);
    auto session = ssl.sub(context);
    REQUIRE(session.valid());
    CHECK_EQ(session.call(999).result, kernel::kStubService);
}

NXTEST(pl_serves_tracked_open_font_in_all_slots) {
    Environment env;
    const auto ttf = read_file(std::filesystem::path(NXRT_TEST_FONT_DIR) / "DejaVuSans.ttf");
    REQUIRE(!ttf.empty());
    config_set("pl", "font_dir", NXRT_TEST_FONT_DIR);
    services::register_pl();
    services::pl_reset();
    auto pl = nxsvc::connect("pl:u");
    REQUIRE(pl.valid());
    uint8_t* arrays = guest_buffer(72);
    REQUIRE(arrays != nullptr);
    const auto output = nxsvc::Args().u64(0x53552D6E65ull)
        .buf_b(arrays, 24).buf_b(arrays + 24, 24).buf_b(arrays + 48, 24);
    auto priority = pl.call(5, output);
    REQUIRE(priority.ok());
    CHECK_EQ(priority.get<uint8_t>(0), 1u);
    CHECK_EQ(priority.get<uint32_t>(4), 6u);
    auto shared = pl.call(4);
    REQUIRE(shared.ok() && shared.copy.size() == 1);
    auto memory = kernel::handle_as<kernel::KSharedMemory>(shared.copy[0]);
    REQUIRE(memory != nullptr && memory->host != 0);
    CHECK_EQ(memory->size, 0x1100000u);
    const auto* bytes = reinterpret_cast<const uint8_t*>(memory->host);
    for (uint32_t i = 0; i < 6; ++i) {
        CHECK(pl.call(0, nxsvc::Args().u32(i)).ok());
        CHECK_EQ(pl.call(1, nxsvc::Args().u32(i)).get<uint32_t>(0), 1u);
        CHECK_EQ(pl.call(2, nxsvc::Args().u32(i)).get<uint32_t>(0), ttf.size());
        const uint32_t offset = 8 + i * (8 + static_cast<uint32_t>(ttf.size()));
        CHECK_EQ(pl.call(3, nxsvc::Args().u32(i)).get<uint32_t>(0), offset);
        uint32_t type, off, size;
        std::memcpy(&type, arrays + i * 4, 4);
        std::memcpy(&off, arrays + 24 + i * 4, 4);
        std::memcpy(&size, arrays + 48 + i * 4, 4);
        CHECK_EQ(type, i);
        CHECK_EQ(off, offset);
        CHECK_EQ(size, ttf.size());
        CHECK(std::equal(ttf.begin(), ttf.end(), bytes + offset));
        CHECK_EQ(be32(bytes + offset - 8), 0x7F9A0218u);
        CHECK_EQ(be32(bytes + offset - 4), uint32_t(ttf.size()) ^ 0x49621806u);
    }
    auto system = nxsvc::connect("pl:s");
    REQUIRE(system.valid());
    CHECK(system.call(6, output).ok());
    const auto pointers = nxsvc::Args().u64(0).buf_b(nullptr, 0).buf_b(nullptr, 0).buf_b(nullptr, 0)
        .buf_c(arrays, 24).buf_c(arrays + 24, 24).buf_c(arrays + 48, 24);
    auto from_pointers = system.call(6, pointers);
    CHECK(from_pointers.ok());
    CHECK_EQ(from_pointers.get<uint32_t>(4), 6u);
    auto invalid_type = pl.call(2, nxsvc::Args().u32(6));
    CHECK(invalid_type.ok());
    CHECK_EQ(invalid_type.get<uint32_t>(0), 0u);
    CHECK_EQ(pl.call(99).result, kernel::kStubService);
}

NXTEST(pl_missing_open_font_does_not_load_console_dump) {
    Environment env;
    Directory dir;
    REQUIRE(!dir.path.empty());
    // Synthetic BFTTF magic/payload, not a console font. An accidental re-enabled dump path would populate slot 0.
    const std::array<uint32_t, 4> fixture = {0x18029A7Fu ^ 0x06186249u, 8u ^ 0x06186249u, 0x01020304u, 0x05060708u};
    {
        std::ofstream out(dir.path / "FontStandard.bfttf", std::ios::binary);
        out.write(reinterpret_cast<const char*>(fixture.data()), sizeof fixture);
        REQUIRE(out.good());
    }
    config_set("pl", "font_dir", dir.path.string().c_str());
    services::pl_reset();
    services::register_pl();
    auto pl = nxsvc::connect("pl:u");
    REQUIRE(pl.valid());
    for (uint32_t i = 0; i < 6; ++i) {
        auto size = pl.call(2, nxsvc::Args().u32(i));
        CHECK(size.ok());
        CHECK_EQ(size.get<uint32_t>(0), 0u);
        CHECK_EQ(pl.call(3, nxsvc::Args().u32(i)).get<uint32_t>(0), 8u * (i + 1));
        CHECK_EQ(pl.call(1, nxsvc::Args().u32(i)).get<uint32_t>(0), 1u);
    }
}

NXTEST(pl_rejects_bad_destinations_without_partial_array_publication) {
    Environment env;
    config_set("pl", "font_dir", NXRT_TEST_FONT_DIR);
    services::register_pl();
    auto pl = nxsvc::connect("pl:u");
    REQUIRE(pl.valid());
    std::array<uint8_t*, 3> arrays;
    for (auto& array : arrays) {
        array = guest_buffer(2 * mem::kPage);
        REQUIRE(array != nullptr);
        std::memset(array, 0xEE, 2 * mem::kPage);
    }
    for (uint32_t cmd : {5u, 6u}) {
        for (size_t bad = 0; bad < arrays.size(); ++bad) {
            for (int kind = 0; kind < 4; ++kind) {
                auto destinations = arrays;
                const auto address = reinterpret_cast<uint64_t>(arrays[bad]);
                if (kind == 0) destinations[bad] = nullptr;
                if (kind == 1) destinations[bad] = reinterpret_cast<uint8_t*>(1);
                if (kind == 2) REQUIRE(mem::protect(address, mem::kPage, mem::Prot::R));
                if (kind == 3) {
                    destinations[bad] += mem::kPage - 4;
                    REQUIRE(mem::protect(address + mem::kPage, mem::kPage, mem::Prot::None));
                }
                auto reply = pl.call(cmd, nxsvc::Args().u64(0)
                    .buf_b(destinations[0], 24).buf_b(destinations[1], 24).buf_b(destinations[2], 24));
                CHECK_EQ(reply.result, kernel::kInvalidAddress);
                CHECK(reply.copy.empty() && reply.move.empty());
                REQUIRE(mem::protect(address, 2 * mem::kPage, mem::Prot::RW));
                for (auto* array : arrays)
                    CHECK(std::all_of(array, array + 2 * mem::kPage, [](uint8_t v) { return v == 0xEE; }));
            }
        }
    }
}

NXTEST(misc_empty_lists_reject_unwritable_spans_without_partial_zeroing) {
    Environment env;
    uint8_t* buffer = guest_buffer(2 * mem::kPage);
    REQUIRE(buffer != nullptr);
    const auto address = reinterpret_cast<uint64_t>(buffer);
    struct List { const char* name; uint32_t command; bool child; };
    for (const auto& entry : {List{"caps:u", 142, false}, List{"mii:u", 3, true},
                             List{"nfc:user", 404, true}, List{"nfp:user", 2, true}}) {
        auto service = nxsvc::connect(entry.name);
        REQUIRE(service.valid());
        if (entry.child) {
            auto made = service.call(0);
            REQUIRE(made.ok());
            service = service.sub(made);
            REQUIRE(service.valid());
        }
        for (int kind = 0; kind < 4; ++kind) {
            std::memset(buffer, 0xEE, 2 * mem::kPage);
            uint8_t* destination = buffer;
            if (kind == 0) destination = nullptr;
            if (kind == 1) destination = reinterpret_cast<uint8_t*>(1);
            if (kind == 2) REQUIRE(mem::protect(address, mem::kPage, mem::Prot::R));
            if (kind == 3) {
                destination += mem::kPage - 4;
                REQUIRE(mem::protect(address + mem::kPage, mem::kPage, mem::Prot::None));
            }
            auto reply = service.call(entry.command, nxsvc::Args().buf_b(destination, 24));
            CHECK_EQ(reply.result, kernel::kInvalidAddress);
            REQUIRE(mem::protect(address, 2 * mem::kPage, mem::Prot::RW));
            CHECK(std::all_of(buffer, buffer + 2 * mem::kPage, [](uint8_t v) { return v == 0xEE; }));
        }
        CHECK(service.call(entry.command, nxsvc::Args().buf_b(buffer, 24)).ok());
        CHECK(std::all_of(buffer, buffer + 24, [](uint8_t v) { return v == 0; }));
        std::memset(buffer, 0xEE, 24);
        CHECK(service.call(entry.command, nxsvc::Args().buf_b(nullptr, 0).buf_c(buffer, 24)).ok());
        CHECK(std::all_of(buffer, buffer + 24, [](uint8_t v) { return v == 0; }));
        CHECK(service.call(entry.command).ok());
    }
}

NXTEST(album_saves_decodable_rgb_png_and_returns_upstream_entry) {
    Environment env;
    Directory dir;
    REQUIRE(!dir.path.empty());
    config_set("album", "dir", dir.path.string().c_str());
    auto album = nxsvc::connect("caps:su");
    REQUIRE(album.valid());
    constexpr uint32_t width = 1280, height = 720;
    uint8_t* image = guest_buffer(width * height * 4);
    uint8_t* application = guest_buffer(0x404);
    REQUIRE(image && application);
    for (size_t i = 0; i < size_t(width) * height; ++i) {
        image[i * 4] = uint8_t(i);
        image[i * 4 + 1] = uint8_t(i >> 8);
        image[i * 4 + 2] = 0xA7;
        image[i * 4 + 3] = 0; // alpha is deliberately ignored, not premultiplied
    }
    REQUIRE(mem::protect(reinterpret_cast<uint64_t>(image), width * height * 4, mem::Prot::R));
    const auto args = nxsvc::Args().u32(0).pad(0x3C).u32(0).align(8).u64(0)
        .buf_a(application, 0x404).buf_a(image, width * height * 4);
    auto saved = album.call(205, args);
    REQUIRE(saved.ok() && saved.out.size() >= 0x20);
    CHECK_EQ(saved.get<uint8_t>(0x18), 1u);
    CHECK_EQ(saved.get<uint8_t>(0x19), 0u);
    CHECK_EQ(saved.get<uint8_t>(0x1F), 1u);
    std::vector<std::filesystem::path> photos;
    for (const auto& entry : std::filesystem::directory_iterator(dir.path))
        if (entry.path().extension() == ".png") photos.push_back(entry.path());
    REQUIRE(photos.size() == 1);
    const auto png = read_file(photos[0]);
    REQUIRE(png.size() > 8);
    CHECK_EQ(saved.get<uint64_t>(0), png.size());
    const uint8_t signature[] = {137, 80, 78, 71, 13, 10, 26, 10};
    CHECK(std::equal(std::begin(signature), std::end(signature), png.begin()));
    std::vector<uint8_t> compressed;
    bool header = false, end = false;
    size_t cursor = 8;
    while (cursor + 12 <= png.size()) {
        const uint32_t size = be32(png.data() + cursor);
        REQUIRE(size <= png.size() - cursor - 12);
        const uint8_t* type = png.data() + cursor + 4;
        const uint8_t* data = type + 4;
        CHECK_EQ(be32(data + size), crc32(0, type, 4 + size));
        if (std::memcmp(type, "IHDR", 4) == 0) {
            REQUIRE(size == 13);
            header = true;
            CHECK_EQ(be32(data), width);
            CHECK_EQ(be32(data + 4), height);
            const uint8_t format[] = {8, 2, 0, 0, 0};
            CHECK(std::equal(std::begin(format), std::end(format), data + 8));
        } else if (std::memcmp(type, "IDAT", 4) == 0) {
            compressed.insert(compressed.end(), data, data + size);
        } else if (std::memcmp(type, "IEND", 4) == 0) {
            CHECK_EQ(size, 0u);
            end = true;
        }
        cursor += size + 12;
    }
    REQUIRE(header && end && cursor == png.size() && !compressed.empty());
    std::vector<uint8_t> decoded((width * 3 + 1) * height);
    uLongf decoded_size = decoded.size();
    REQUIRE(uncompress(decoded.data(), &decoded_size, compressed.data(), compressed.size()) == Z_OK);
    CHECK_EQ(decoded_size, decoded.size());
    for (uint32_t y = 0; y < height; ++y) {
        const uint8_t* row = decoded.data() + y * (width * 3 + 1);
        CHECK_EQ(row[0], 0u);
        for (uint32_t x = 0; x < width; ++x)
            if (std::memcmp(row + 1 + x * 3, image + (size_t(y) * width + x) * 4, 3) != 0) {
                CHECK_MSG(false, "PNG pixels differ from submitted RGBA image with alpha dropped");
                return;
            }
    }
    // Upstream policy: an undersized screenshot is logged and returns a zero entry, not a saved photo.
    auto short_image = album.call(205, nxsvc::Args().u32(0).pad(0x4C).buf_a(image, 4));
    CHECK(short_image.ok());
    CHECK_EQ(short_image.get<uint64_t>(0), 0u);
    CHECK_EQ(short_image.get<uint8_t>(0x1F), 0u);
}

NXTEST(hwopus_selective_manager_preserves_virtual_reservation_without_other_services) {
    Environment env;
    ipc::registry_reset();
    auto account = std::make_shared<ipc::Service>("acc:u0");
    ipc::register_service("acc:u0", [account] { return account; });
    services::register_hwopus_service();
    CHECK(ipc::make_service("acc:u0") == account);
    for (const char* name : {"stpl:u", "ldr:ro", "mm:u", "audren:u", "aoc:u", "csrng", "caps:u"})
        CHECK(!ipc::has_service(name));
    auto manager = nxsvc::connect("hwopus");
    REQUIRE(manager.valid());
    uint8_t* input = guest_buffer(mem::kPage);
    uint8_t* output = guest_buffer(mem::kPage);
    REQUIRE(input && output);
    const uint32_t parameters[] = {48000, 2, 1, 1, 0, 0};
    std::memcpy(input, parameters, sizeof parameters);
    REQUIRE(mem::protect(reinterpret_cast<uint64_t>(input), mem::kPage, mem::Prot::R));
    std::memset(output, 0xEE, mem::kPage);
    const auto handles = kernel::handle_count();
    for (uint32_t command : {1u, 3u, 5u, 7u, 8u, 9u}) {
        nxsvc::Args args;
        if (command == 3 || command == 7 || command == 9)
            args.buf_x(input, command == 3 ? 0x110 : 0x118);
        else
            args.u32(48000).u32(2).u32(0).u32(0);
        const auto reply = manager.call(command, args.buf_b(output, mem::kPage));
        REQUIRE(reply.ok());
        REQUIRE(reply.out.size() >= sizeof(uint32_t));
        CHECK_EQ(reply.get<uint32_t>(0), 0x8000u);
        CHECK(reply.move.empty() && reply.copy.empty() && reply.objects.empty());
        CHECK(std::all_of(reply.out.begin() + sizeof(uint32_t), reply.out.end(), [](uint8_t v) { return v == 0; }));
        CHECK_EQ(kernel::handle_count(), handles);
        CHECK(std::all_of(output, output + mem::kPage, [](uint8_t v) { return v == 0xEE; }));
    }
}

NXTEST(hwopus_compatibility_queries_reject_unreadable_input_without_publication) {
    Environment env;
    ipc::registry_reset();
    services::register_hwopus_service();
    auto manager = nxsvc::connect("hwopus");
    REQUIRE(manager.valid());
    uint8_t* input = guest_buffer(2 * mem::kPage);
    uint8_t* output = guest_buffer(mem::kPage);
    REQUIRE(input && output);
    std::memset(output, 0xEE, mem::kPage);
    REQUIRE(mem::protect(reinterpret_cast<uint64_t>(input) + mem::kPage, mem::kPage, mem::Prot::None));
    const auto handles = kernel::handle_count();
    for (uint32_t command : {3u, 7u, 9u}) {
        for (const void* source : {static_cast<const void*>(nullptr), reinterpret_cast<const void*>(1),
                                  static_cast<const void*>(input + mem::kPage - 4)}) {
            for (bool pointer : {false, true}) {
                nxsvc::Args args;
                if (pointer) args.buf_x(source, 0x118);
                else args.buf_a(source, 0x118).buf_x(input, 0x118);
                const auto reply = manager.call(command, args.buf_b(output, mem::kPage));
                CHECK_EQ(reply.result, kernel::kInvalidAddress);
                CHECK(reply.move.empty() && reply.copy.empty() && reply.objects.empty());
                CHECK_EQ(reply.get<uint32_t>(0), 0u);
                CHECK_EQ(kernel::handle_count(), handles);
                CHECK(std::all_of(output, output + mem::kPage, [](uint8_t v) { return v == 0xEE; }));
            }
        }
    }
}

NXTEST(hwopus_refuses_all_decoder_opens_without_objects_or_silent_output) {
    Environment env;
    auto manager = nxsvc::connect("hwopus");
    REQUIRE(manager.valid());
    uint8_t* input = guest_buffer(mem::kPage);
    uint8_t* output = guest_buffer(mem::kPage);
    REQUIRE(input && output);
    const uint32_t parameters[] = {48000, 2};
    std::memcpy(input, parameters, sizeof parameters);
    std::memset(output, 0xEE, mem::kPage);
    for (uint32_t command : {0u, 2u, 4u, 6u}) {
        const auto reply = manager.call(command, nxsvc::Args().u32(48000).u32(2).u32(0x8000)
            .buf_a(input, 0x118).buf_b(output, mem::kPage));
        CHECK_EQ(reply.svc_rc, kernel::kOk);
        CHECK_EQ(reply.result, services::res(11, 1));
        CHECK(reply.move.empty() && reply.copy.empty() && reply.objects.empty());
        CHECK(std::all_of(output, output + mem::kPage, [](uint8_t v) { return v == 0xEE; }));
    }
    auto unknown = manager.call(999);
    CHECK_EQ(unknown.result, kernel::kStubService);
    CHECK(unknown.move.empty() && unknown.copy.empty());
}

namespace {
// CloneCurrentObjectEx (control method 4), as the SDK duplicates its bsd:s sessions.
nxsvc::Session clone_session(const nxsvc::Session& session, uint32_t tag) {
    nxsvc::MsgBuf message;
    hipc::Message request;
    request.type = hipc::kInvoke2ManagerMethodOld;
    const uint32_t words[] = {nxsvc::kSfci, 0, 4, 0, tag};
    request.raw.assign(reinterpret_cast<const uint8_t*>(words), reinterpret_cast<const uint8_t*>(words) + sizeof words);
    std::string error;
    if (hipc::build(request, message.p, 0x100 / 4, &error) == 0) return {};
    if (ipc::send_sync_request(nullptr, session.handle(), reinterpret_cast<uint64_t>(message.p), 0x100) != 0) return {};
    hipc::Message reply;
    if (!hipc::parse(message.p, 0x100 / 4, reply, &error) || reply.raw.size() < 16 || reply.move.size() != 1) return {};
    uint32_t result = 0;
    std::memcpy(&result, reply.raw.data() + 8, sizeof result);
    return result == 0 ? nxsvc::Session(reply.move[0]) : nxsvc::Session();
}

// Source-predicted public wire shapes; the config word is an arbitrary fixture value (the real one is unobserved).
nxsvc::Args bsd_register_client() { return nxsvc::Args().with_pid().u32(1).pad(4).u64(0); }
nxsvc::Args bsd_start_monitoring() { return nxsvc::Args().with_pid().u64(0); }
}  // namespace

NXTEST(bsd_selective_socket_service_initializes_local_client_without_networking) {
    Environment env;
    ipc::registry_reset();
    services::register_socket_service();
    for (const char* name : {"bsd:u", "bsd:a", "bsdcfg", "sfdnsres", "nsd:u", "nifm:u", "ssl", "stpl:u"})
        CHECK(!ipc::has_service(name));
    const auto handles = kernel::handle_count();
    {
        auto monitor = nxsvc::connect("bsd:s");
        REQUIRE(monitor.valid());
        auto monitor_copy = clone_session(monitor, 1);
        REQUIRE(monitor_copy.valid());
        auto client = nxsvc::connect("bsd:s");
        REQUIRE(client.valid());
        REQUIRE(client.to_domain() == 1u);
        auto pooled = clone_session(client, 0);
        REQUIRE(pooled.valid());
        REQUIRE(pooled.to_domain() == 1u);
        const auto registered = pooled.call(36, bsd_register_client());
        REQUIRE(registered.ok());
        CHECK_EQ(registered.get<uint32_t>(0), 0u);
        CHECK(registered.copy.empty() && registered.move.empty() && registered.objects.empty());
        const auto monitoring = monitor_copy.call(1, bsd_start_monitoring());
        CHECK(monitoring.ok());
        CHECK(monitoring.copy.empty() && monitoring.move.empty());
        for (uint32_t command : {0u, 2u, 3u, 13u, 14u, 18u, 26u, 28u, 33u, 200u, 201u}) {
            const auto reply = client.call(command, nxsvc::Args().with_pid().u32(2).u32(1).u32(0).pad(4).u64(0));
            CHECK_EQ(reply.result, kernel::kStubService);
            CHECK(reply.copy.empty() && reply.move.empty() && reply.objects.empty());
        }
    }
    CHECK_EQ(kernel::handle_count(), handles);
}

NXTEST(bsd_selective_init_refuses_malformed_requests_and_releases_with_last_client_session) {
    Environment env;
    ipc::registry_reset();
    services::register_socket_service();
    auto monitor = nxsvc::connect("bsd:s");
    auto client = nxsvc::connect("bsd:s");
    REQUIRE(monitor.valid() && client.valid());
    REQUIRE(client.to_domain() == 1u);
    CHECK_EQ(monitor.call(1, bsd_start_monitoring()).result, kernel::kInvalidState);
    CHECK_EQ(client.call(36, nxsvc::Args().u32(1).pad(4).u64(0)).result, kernel::kInvalidCombination);
    CHECK_EQ(client.call(36, nxsvc::Args().with_pid().u32(1)).result, kernel::kInvalidSize);
    CHECK_EQ(client.call(36, bsd_register_client().hcopy(monitor.handle())).result, kernel::kInvalidCombination);
    CHECK_EQ(monitor.call(1, bsd_start_monitoring()).result, kernel::kInvalidState);

    auto pooled = clone_session(client, 0);
    REQUIRE(pooled.valid());
    REQUIRE(client.call(36, bsd_register_client()).ok());
    auto other = nxsvc::connect("bsd:s");
    REQUIRE(other.valid());
    CHECK_EQ(other.call(36, bsd_register_client()).result, kernel::kInvalidState);
    CHECK_EQ(client.call(36, bsd_register_client()).result, kernel::kInvalidState);
    CHECK_EQ(monitor.call(1, nxsvc::Args().u64(0)).result, kernel::kInvalidCombination);
    CHECK(monitor.call(1, bsd_start_monitoring()).ok());

    client.close();
    CHECK(monitor.call(1, bsd_start_monitoring()).ok());
    pooled.close();
    CHECK_EQ(monitor.call(1, bsd_start_monitoring()).result, kernel::kInvalidState);
    CHECK(other.call(36, bsd_register_client()).ok());
}

NXTEST(bcat_creator_domain_retains_local_child_until_last_session_closes) {
    Environment env;
    ipc::registry_reset();
    auto bsd = std::make_shared<ipc::Service>("bsd:s");
    ipc::register_service("bsd:s", [bsd] { return bsd; });
    services::register_bcat_service();
    CHECK(ipc::make_service("bsd:s") == bsd);
    for (const char* name : {"bcat:a", "bcat:m", "bcat:s", "ssl:s", "ssl", "nifm:u", "sfdnsres", "stpl:u"})
        CHECK(!ipc::has_service(name));
    const auto handles = kernel::handle_count();
    auto root = nxsvc::connect("bcat:u");
    REQUIRE(root.valid());
    REQUIRE(root.to_domain() == 1u);
    std::weak_ptr<ipc::Service> service;
    std::weak_ptr<ipc::DomainState> domain;
    {
        const auto session = kernel::handle_as<ipc::KSession>(root.handle());
        REQUIRE(session && session->domain && session->dom);
        service = session->svc;
        domain = session->dom;
    }
    auto pooled1 = clone_session(root, 0);
    auto pooled2 = clone_session(root, 0);
    REQUIRE(pooled1.valid() && pooled2.valid());
    REQUIRE(pooled1.to_domain() == 1u);
    REQUIRE(pooled2.to_domain() == 1u);
    root.close();
    CHECK(!service.expired() && !domain.expired());
    pooled1.close();
    CHECK(!service.expired() && !domain.expired());
    const auto created = pooled2.call(0, nxsvc::Args().with_pid().u64(0));
    REQUIRE(created.ok());
    REQUIRE(created.objects.size() == 1u);
    CHECK(created.copy.empty() && created.move.empty());
    std::weak_ptr<ipc::Service> child;
    {
        const auto session = kernel::handle_as<ipc::KSession>(pooled2.handle());
        REQUIRE(session && session->dom);
        const auto entry = session->dom->objects.find(created.objects[0]);
        REQUIRE(entry != session->dom->objects.end());
        child = entry->second;
    }
    const auto refused = pooled2.call(10100, {}, created.objects[0]);
    CHECK_EQ(refused.result, kernel::kStubService);
    CHECK(refused.copy.empty() && refused.move.empty() && refused.objects.empty());
    CHECK(!child.expired());
    pooled2.close();
    CHECK(service.expired() && domain.expired() && child.expired());
    CHECK_EQ(kernel::handle_count(), handles);
}

NXTEST(bcat_creator_session_owns_child_but_refuses_storage_and_delivery) {
    Environment env;
    ipc::registry_reset();
    services::register_bcat_service();
    const auto handles = kernel::handle_count();
    auto root = nxsvc::connect("bcat:u");
    REQUIRE(root.valid());
    const auto created = root.call(0, nxsvc::Args().with_pid().u64(0));
    REQUIRE(created.ok());
    REQUIRE(created.move.size() == 1u);
    CHECK(created.copy.empty() && created.objects.empty());
    auto child = root.sub(created);
    REQUIRE(child.valid());
    std::weak_ptr<ipc::Service> owned_child;
    {
        const auto session = kernel::handle_as<ipc::KSession>(child.handle());
        REQUIRE(session);
        owned_child = session->svc;
    }
    uint8_t* output = guest_buffer(mem::kPage);
    REQUIRE(output);
    std::memset(output, 0xA5, mem::kPage);
    for (uint32_t command : {1u, 2u, 999u}) {
        const auto reply = root.call(command, nxsvc::Args().with_pid().u64(0)
            .buf_a(nullptr, 16).buf_b(output, mem::kPage));
        CHECK_EQ(reply.svc_rc, kernel::kOk);
        CHECK_EQ(reply.result, kernel::kStubService);
        CHECK(reply.copy.empty() && reply.move.empty() && reply.objects.empty());
        CHECK(std::all_of(output, output + mem::kPage, [](uint8_t v) { return v == 0xA5; }));
        CHECK_EQ(kernel::handle_count(), handles + 2);
    }
    root.close();
    CHECK(!owned_child.expired());
    for (uint32_t command : {10100u, 20300u, 20301u, 999u}) {
        const auto reply = child.call(command, nxsvc::Args().u64(0).buf_b(output, mem::kPage));
        CHECK_EQ(reply.result, kernel::kStubService);
        CHECK(reply.copy.empty() && reply.move.empty() && reply.objects.empty());
        CHECK(std::all_of(output, output + mem::kPage, [](uint8_t v) { return v == 0xA5; }));
        CHECK_EQ(kernel::handle_count(), handles + 1);
    }
    child.close();
    CHECK(owned_child.expired());
    CHECK_EQ(kernel::handle_count(), handles);
}

NXTEST(bcat_creator_rejects_malformed_requests_without_objects) {
    Environment env;
    ipc::registry_reset();
    services::register_bcat_service();
    auto root = nxsvc::connect("bcat:u");
    REQUIRE(root.valid());
    REQUIRE(root.to_domain() == 1u);
    const auto handles = kernel::handle_count();
    const auto no_pid = root.call(0, nxsvc::Args().u64(0));
    CHECK_EQ(no_pid.result, kernel::kInvalidCombination);
    CHECK(no_pid.copy.empty() && no_pid.move.empty() && no_pid.objects.empty());
    const auto short_body = root.call(0, nxsvc::Args().with_pid().u32(0));
    CHECK_EQ(short_body.result, kernel::kInvalidSize);
    CHECK(short_body.copy.empty() && short_body.move.empty() && short_body.objects.empty());
    const nxsvc::Args unexpected[] = {
        nxsvc::Args().with_pid().u64(0).hcopy(root.handle()),
        nxsvc::Args().with_pid().u64(0).buf_a(nullptr, 8),
        nxsvc::Args().with_pid().u64(0).buf_b(nullptr, 8),
        nxsvc::Args().with_pid().u64(0).buf_w(nullptr, 8),
        nxsvc::Args().with_pid().u64(0).buf_x(nullptr, 8),
        nxsvc::Args().with_pid().u64(0).buf_c(nullptr, 8),
    };
    for (const auto& args : unexpected) {
        const auto reply = root.call(0, args);
        CHECK_EQ(reply.result, kernel::kInvalidCombination);
        CHECK(reply.copy.empty() && reply.move.empty() && reply.objects.empty());
        CHECK_EQ(kernel::handle_count(), handles);
    }
}

NXTEST(album_rejects_unreadable_images_before_filesystem_side_effects) {
    Environment env;
    Directory dir;
    REQUIRE(!dir.path.empty());
    const auto output = dir.path / "photos";
    config_set("album", "dir", output.string().c_str());
    auto album = nxsvc::connect("caps:su");
    REQUIRE(album.valid());
    constexpr size_t image_bytes = 1280 * 720 * 4;
    uint8_t* image = guest_buffer(image_bytes);
    REQUIRE(image != nullptr);
    REQUIRE(mem::protect(reinterpret_cast<uint64_t>(image) + image_bytes - mem::kPage, mem::kPage, mem::Prot::None));
    for (uint32_t cmd : {203u, 205u, 210u}) {
        for (const void* source : {static_cast<const void*>(nullptr), reinterpret_cast<const void*>(1),
                                   static_cast<const void*>(image)}) {
            auto reply = album.call(cmd, nxsvc::Args().u32(0).pad(0x4C).buf_a(source, image_bytes));
            CHECK_EQ(reply.result, kernel::kInvalidAddress);
            CHECK(reply.copy.empty() && reply.move.empty());
            CHECK(!std::filesystem::exists(output));
        }
    }
}

NXTEST(keyboard_broker_returns_only_matching_answers_and_cancellation) {
    namespace keyboard = services::swkbdui;
    config_clear();
    CHECK(!keyboard::prompt_enabled());
    keyboard::Request request;
    request.header = "Your name?";
    request.initial = "Jo";
    request.max_len = 10;
    for (bool accept : {true, false}) {
        std::string text = "unchanged";
        std::promise<bool> answered;
        auto result = answered.get_future();
        std::thread worker([&] { answered.set_value(keyboard::ask(request, &text)); });
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
        uint64_t id = 0;
        while (!(id = keyboard::pending(nullptr)) && std::chrono::steady_clock::now() < deadline)
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        // CTest's timeout catches an unexpected broker deadlock; never detach a test thread with borrowed state.
        CHECK(id != 0);
        keyboard::Request seen;
        CHECK_EQ(keyboard::pending(&seen), id);
        CHECK_EQ(seen.header, request.header);
        CHECK_EQ(seen.initial, request.initial);
        CHECK_EQ(seen.max_len, request.max_len);
        keyboard::answer(id + 1, true, "wrong");
        CHECK(result.wait_for(std::chrono::milliseconds(10)) == std::future_status::timeout);
        CHECK_EQ(keyboard::pending(nullptr), id);
        keyboard::answer(id, accept, "New name");
        worker.join();
        CHECK_EQ(result.get(), accept);
        CHECK_EQ(text, accept ? "New name" : "unchanged");
        CHECK_EQ(keyboard::pending(nullptr), 0u);
    }
}
