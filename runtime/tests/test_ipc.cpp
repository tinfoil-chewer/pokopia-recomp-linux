// SPDX-License-Identifier: GPL-3.0-or-later
// HIPC/CMIF service framework: sessions, sm:, stub services, domains, TIPC, control messages and the SVC entry points.
#include "test_framework.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstring>
#include <memory>
#include <stdexcept>
#include <string>
#include <thread>
#include <utility>
#include <vector>
#ifndef _WIN32
#include <filesystem>
#include <fstream>
#include <unistd.h>
#endif

#include "data/hipc_vectors.h"
#include "nxrt/config.h"
#include "nxrt/hipc.h"
#include "nxrt/ipc.h"
#include "nxrt/kernel.h"
#include "nxrt/nxmodule.h"
#include "nxrt/abi.h"
#include "nxrt/memory.h"
#include "nxrt/log.h"
#include "nxrt/services.h"
#include "nxrt/services_api.h"
#include "nxrt/svc.h"

NXTEST_GROUP(ipc)

#ifndef _WIN32
namespace nxrt::services { void am_reset(); }
#endif

namespace {

using nxrt::hipc::BufDesc;
using nxrt::hipc::Message;
using nxrt::ipc::Request;
using nxrt::ipc::Response;
using nxrt::ipc::Service;
using nxrt::ipc::StubService;
using nxrt_test::HipcVec;

constexpr uint32_t kSfci = 0x49434653u;
constexpr uint32_t kSfco = 0x4F434653u;
constexpr uint32_t kStub = nxrt::kernel::kStubService;
constexpr uint32_t kMsgWords = 0x100 / 4;
constexpr uint64_t kAddr39 = 1ull << 39;

uint32_t g_copy_handle = 0;   // handed back as a copy handle by test:svc command 7 when non-zero

// A 16-byte aligned 0x1000-byte message buffer, like the TLS region.
struct Buf {
    alignas(16) uint32_t storage[0x1000 / sizeof(uint32_t)]{};
    uint32_t* p = storage;
    Buf() = default;
    Buf(const Buf&) = delete;
    Buf& operator=(const Buf&) = delete;
    uint64_t addr() const { return reinterpret_cast<uint64_t>(p); }
};

struct GuestPage {
    bool was_initialized = nxrt::mem::initialised();
    uint64_t addr = nxrt::mem::alloc_kernel(0x1000);
    ~GuestPage() { if (!was_initialized) nxrt::mem::shutdown(); }
};

template <class T>
void put(std::vector<uint8_t>& v, T x) {
    const size_t o = v.size();
    v.resize(o + sizeof(T));
    std::memcpy(v.data() + o, &x, sizeof(T));
}

template <class... Ts>
std::vector<uint8_t> pack(Ts... xs) {
    std::vector<uint8_t> v;
    (put(v, xs), ...);
    return v;
}

// CmifInHeader + payload.
std::vector<uint8_t> raw_sfci(uint32_t method, const std::vector<uint8_t>& payload = {}) {
    std::vector<uint8_t> v = pack(kSfci, uint16_t{0}, uint16_t{0}, method, uint32_t{0});
    v.insert(v.end(), payload.begin(), payload.end());
    return v;
}

// A CMIF request (message type 4) for `method`.
Message cmif(uint32_t method, const std::vector<uint8_t>& payload = {}) {
    Message m;
    m.type = nxrt::hipc::kInvoke2MethodOld;
    m.raw = raw_sfci(method, payload);
    return m;
}

// A domain request (type 4): CmifDomainMessageInHeader, then the SFCI request for an invoke, then the object ids.
Message domain_msg(uint32_t target, uint8_t kind, uint32_t method, const std::vector<uint8_t>& payload,
                   const std::vector<uint32_t>& objs = {}) {
    Message m;
    m.type = nxrt::hipc::kInvoke2MethodOld;
    const std::vector<uint8_t> sf = kind == 1 ? raw_sfci(method, payload) : std::vector<uint8_t>{};
    m.raw = pack(kind, static_cast<uint8_t>(objs.size()), static_cast<uint16_t>(sf.size()), target, uint32_t{0}, uint32_t{0});
    m.raw.insert(m.raw.end(), sf.begin(), sf.end());
    for (uint32_t id : objs) put(m.raw, id);
    return m;
}

// Writes the message into `b` without sending it.
bool build_into(Buf& b, const Message& m) {
    std::string err;
    if (nxrt::hipc::build(m, b.p, kMsgWords, &err) != 0) return true;
    CHECK_MSG(false, "hipc::build failed: " + err);
    return false;
}

// Writes the request into `b`, sends it on `h` (0x100 bytes) and returns the SVC result. The reply then sits in `b`.
uint32_t send_msg(Buf& b, uint32_t h, const Message& m) {
    if (!build_into(b, m)) return 0xFFFFFFFFu;
    return nxrt::ipc::send_sync_request(nullptr, h, b.addr(), 0x100);
}

struct Reply {
    bool ok = false;
    Message msg;
};

Reply reply_of(const Buf& b) {
    Reply r;
    std::string err;
    r.ok = nxrt::hipc::parse(b.p, kMsgWords, r.msg, &err);
    if (!r.ok) std::fprintf(stderr, "    reply does not parse: %s\n", err.c_str());
    return r;
}

// A little-endian u32 at `off`, or a marker value when the data is shorter.
uint32_t at32(const std::vector<uint8_t>& v, size_t off) {
    uint32_t x = 0xDEADDEADu;
    if (off + 4 <= v.size()) std::memcpy(&x, v.data() + off, 4);
    return x;
}

#ifndef _WIN32
uint64_t at64(const std::vector<uint8_t>& v, size_t off) {
    uint64_t x = 0xDEADDEADDEADDEADull;
    if (off + 8 <= v.size()) std::memcpy(&x, v.data() + off, 8);
    return x;
}
#endif

// CMIF result of a non-domain reply (SFCO at +0) or of a domain reply (SFCO at +16).
uint32_t result_of(const Reply& r, size_t sfco_at = 0) { return at32(r.msg.raw, sfco_at + 8); }

#ifdef _WIN32
bool contains(const std::vector<std::string>& v, const std::string& s) { return std::find(v.begin(), v.end(), s) != v.end(); }
#endif

uint32_t connect(const char* name) {
    uint32_t h = 0;
    CHECK_EQ(nxrt::ipc::connect_named_port(name, &h), 0u);
    return h;
}

// sm GetServiceHandle through the sm session: the move handle of the new session (0 on failure).
uint32_t get_service(uint32_t sm, const char* name) {
    char n[8] = {};
    std::strncpy(n, name, 8);
    Buf b;
    CHECK_EQ(send_msg(b, sm, cmif(1, std::vector<uint8_t>(n, n + 8))), 0u);
    Reply r = reply_of(b);
    CHECK_EQ(result_of(r), 0u);
    return r.msg.move.empty() ? 0 : r.msg.move[0];
}

// Converts the session `h` into a domain; returns the object id of its service (1).
uint32_t convert(uint32_t h) {
    Buf b;
    Message m;
    m.type = nxrt::hipc::kInvoke2ManagerMethod;
    m.raw = raw_sfci(0);
    CHECK_EQ(send_msg(b, h, m), 0u);
    Reply r = reply_of(b);
    CHECK_EQ(result_of(r), 0u);
    return at32(r.msg.raw, 16);
}

// The domain tests attach an object to a domain session directly (KSession::dom is public).
std::shared_ptr<nxrt::ipc::DomainState> domain_of(uint32_t h) {
    auto s = nxrt::kernel::handle_as<nxrt::ipc::KSession>(h);
    return s ? s->dom : nullptr;
}

// ---- test services ------------------------------------------------------------------------------------------------------

std::shared_ptr<Service> make_obj_service() {
    auto s = std::make_shared<Service>("test:obj");
    s->add_cmd(1, "value", [](Request&, Response& o) -> uint32_t {
        o.push<uint32_t>(0xCAFEu);
        return 0;
    });
    return s;
}

std::shared_ptr<Service> make_test_service() {
    auto s = std::make_shared<Service>("test:svc");
    // 5 add(u32 a, u32 b) -> u32 sum, u64 constant
    s->add_cmd(5, "add", [](Request& r, Response& o) -> uint32_t {
        o.push<uint32_t>(r.arg<uint32_t>(0) + r.arg<uint32_t>(4));
        o.push<uint64_t>(0x0123456789ABCDEFull);
        return 0;
    });
    // 6 upper-cases the A buffer into the B buffer
    s->add_cmd(6, "upper", [](Request& r, Response&) -> uint32_t {
        const nxrt::ipc::Buffer in = r.in_buf(0);
        const nxrt::ipc::Buffer out = r.out_buf(0);
        if (!in.addr || !out.addr) return nxrt::kernel::kInvalidAddress;
        const uint64_t n = std::min(in.size, out.size);
        const char* src = reinterpret_cast<const char*>(in.addr);
        char* dst = reinterpret_cast<char*>(out.addr);
        for (uint64_t i = 0; i < n; ++i) dst[i] = (src[i] >= 'a' && src[i] <= 'z') ? static_cast<char>(src[i] - 32) : src[i];
        return 0;
    });
    // 7 returns a new object (test:obj) and, when set, a copy handle
    s->add_cmd(7, "make_obj", [](Request&, Response& o) -> uint32_t {
        o.push_object(make_obj_service());
        if (g_copy_handle) o.out_copy.push_back(g_copy_handle);
        return 0;
    });
    // 8 fails with 0x2A02 after writing output (which must be dropped)
    s->add_cmd(8, "fail", [](Request&, Response& o) -> uint32_t {
        o.push<uint32_t>(0xDEADu);
        return 0x2A02;
    });
    // 10 reports how many interfaces it got moved in, and whether the first is a session
    s->add_cmd(10, "in_services", [](Request& r, Response& o) -> uint32_t {
        o.push<uint32_t>(static_cast<uint32_t>(r.in_services.size()));
        o.push<uint32_t>(!r.in_services.empty() && r.in_services[0] ? 1u : 0u);
        return 0;
    });
    // 11 throws
    s->add_cmd(11, "throws", [](Request&, Response&) -> uint32_t { throw std::runtime_error("boom"); });
    return s;
}

std::shared_ptr<Service> make_big_service() {
    auto s = std::make_shared<Service>("test:big");
    s->add_cmd(1, "big", [](Request&, Response& o) -> uint32_t {
        o.out.assign(300, 0x5A);   // does not fit a 0x100-byte message
        return 0;
    });
    return s;
}

void register_test_services() {
    nxrt::ipc::register_service("test:svc", [] { return make_test_service(); });
    nxrt::ipc::register_service("test:obj", [] { return make_obj_service(); });
    nxrt::ipc::register_service("test:big", [] { return make_big_service(); });
}

// Every case starts from an empty registry and handle table, with the test services registered.
void fresh() {
    nxrt::ipc::registry_reset();
    nxrt::kernel::handles_reset();
    g_copy_handle = 0;
    register_test_services();
}

}  // namespace

#ifndef _WIN32
namespace {
struct ContextDirectory {
    std::filesystem::path root;
    ContextDirectory() {
        auto pattern = (std::filesystem::current_path() / "ectx-test-XXXXXX").string();
        const char* created = mkdtemp(pattern.data());
        CHECK_MSG(created != nullptr, "create isolated error-context fixture");
        if (created) root = created;
    }
    ~ContextDirectory() {
        fresh();
        if (!root.empty()) {
            std::error_code error;
            std::filesystem::remove_all(root, error);
            CHECK_MSG(!error, "remove isolated error-context fixture");
        }
    }
    std::string path() const { return (root / "registry").string(); }
    std::filesystem::path record(unsigned id) const { return root / "registry" / (std::to_string(id) + ".ctx"); }
};
std::string context_bytes(const std::filesystem::path& path) {
    std::ifstream input(path, std::ios::binary);
    CHECK_MSG(bool(input), "read retained private fixture");
    return {std::istreambuf_iterator<char>(input), std::istreambuf_iterator<char>()};
}
void context_file(const std::filesystem::path& path, const std::string& value) {
    std::ofstream output(path, std::ios::binary | std::ios::trunc);
    output.write(value.data(), static_cast<std::streamsize>(value.size()));
    output.close();
    CHECK_MSG(bool(output), "write controlled context fixture");
}
uint32_t registrar(uint32_t writer) {
    Buf wire;
    CHECK_EQ(send_msg(wire, writer, cmif(0)), 0u);
    const auto reply = reply_of(wire);
    CHECK_EQ(result_of(reply), 0u);
    return reply.msg.move.empty() ? 0 : reply.msg.move[0];
}
Reply submit_context(uint32_t handle, uint32_t method, const std::vector<uint8_t>& raw, uint64_t pointer, uint64_t size) {
    Buf wire;
    auto message = cmif(method, raw);
    message.send.push_back({pointer, size, 0});
    CHECK_EQ(send_msg(wire, handle, message), 0u);
    return reply_of(wire);
}
}

NXTEST(csrng_fills_only_the_requested_output_and_refuses_invalid_memory) {
    fresh();
    nxrt::services::register_csrng_service();
    GuestPage memory;
    REQUIRE(memory.addr != 0);
    auto* out = reinterpret_cast<uint8_t*>(memory.addr);
    std::memset(out, 0xa5, 0x1000);
    const auto service = get_service(connect("sm:"), "csrng");
    Buf wire;
    CHECK_EQ(send_msg(wire, service, cmif(0)), 0u);
    CHECK(result_of(reply_of(wire)) != 0u);
    auto generate = [&](uint64_t address, uint32_t size) {
        auto message = cmif(0);
        message.recv_list_flags = 2;
        message.recv_list.push_back({address, size});
        CHECK_EQ(send_msg(wire, service, message), 0u);
        return result_of(reply_of(wire));
    };
    CHECK_EQ(generate(memory.addr, 64), 0u);
    CHECK(std::any_of(out, out + 64, [](uint8_t byte) { return byte != 0xa5; }));
    CHECK(std::all_of(out + 64, out + 0x1000, [](uint8_t byte) { return byte == 0xa5; }));
    CHECK_EQ(generate(0, 0), 0u);
    CHECK(generate(0, 64) != 0u);
    CHECK(nxrt::mem::protect(memory.addr, 0x1000, nxrt::mem::Prot::R));
    CHECK(generate(memory.addr, 64) != 0u);
    CHECK(nxrt::mem::protect(memory.addr, 0x1000, nxrt::mem::Prot::RW));
}

NXTEST(romfs_mount_uses_real_domain_storage_and_rejects_writes_or_invalid_reads) {
    fresh();
    ContextDirectory directory;
    REQUIRE(!directory.root.empty());
    const auto source = directory.root / "payload.bin";
    const std::string payload("synthetic\0ROMFS", 15);
    context_file(source, payload);
    CHECK(!nxrt::services::register_romfs_service("relative-root"));
    REQUIRE(nxrt::services::register_romfs_service(directory.root.string()));
    GuestPage memory;
    REQUIRE(memory.addr != 0);
    auto* out = reinterpret_cast<uint8_t*>(memory.addr);
    const auto fsp = get_service(connect("sm:"), "fsp-srv");
    const auto root = convert(fsp);
    Buf wire;
    CHECK_EQ(send_msg(wire, fsp, domain_msg(root, 1, 200, {})), 0u);
    CHECK(result_of(reply_of(wire), 16) != 0u);
    CHECK_EQ(send_msg(wire, fsp, domain_msg(root, 1, 1005, {})), 0u);
    CHECK(result_of(reply_of(wire), 16) != 0u);
    auto initialize = domain_msg(root, 1, 1, pack(uint64_t{0}));
    CHECK_EQ(send_msg(wire, fsp, initialize), 0u);
    CHECK(result_of(reply_of(wire), 16) != 0u); // A zero PID without its descriptor is not initialization.
    initialize.has_pid = true;
    CHECK_EQ(send_msg(wire, fsp, initialize), 0u);
    CHECK_EQ(result_of(reply_of(wire), 16), 0u);
    auto access_log_mode = [&] {
        CHECK_EQ(send_msg(wire, fsp, domain_msg(root, 1, 1005, {})), 0u);
        const auto response = reply_of(wire);
        CHECK_EQ(result_of(response, 16), 0u);
        return at32(response.msg.raw, 32);
    };
    CHECK_EQ(access_log_mode(), 0u);
    CHECK_EQ(send_msg(wire, fsp, domain_msg(root, 1, 1004, pack(uint32_t{0}))), 0u);
    CHECK_EQ(result_of(reply_of(wire), 16), 0u);
    for (uint32_t mode : {1u, 2u, 3u, UINT32_MAX}) {
        CHECK_EQ(send_msg(wire, fsp, domain_msg(root, 1, 1004, pack(mode))), 0u);
        CHECK(result_of(reply_of(wire), 16) != 0u);
        CHECK_EQ(access_log_mode(), 0u);
    }
    const auto session = std::dynamic_pointer_cast<nxrt::ipc::KSession>(nxrt::kernel::handle_get(fsp));
    REQUIRE(session && session->svc);
    nxrt::ipc::Request truncated;
    nxrt::ipc::Response rejected;
    truncated.cmd = 1004;
    CHECK(session->svc->handle(truncated, rejected) != 0u);
    CHECK_EQ(send_msg(wire, fsp, domain_msg(root, 1, 200, {})), 0u);
    auto reply = reply_of(wire);
    CHECK_EQ(result_of(reply, 16), 0u);
    REQUIRE(at32(reply.msg.raw, 0) == 1u);
    CHECK(reply.msg.copy.empty() && reply.msg.move.empty());
    const auto storage = at32(reply.msg.raw, 32);
    CHECK_EQ(send_msg(wire, fsp, domain_msg(root, 2, 0, {})), 0u);
    auto storage_call = [&](uint32_t command, const std::vector<uint8_t>& args, uint64_t capacity = 0) {
        auto message = domain_msg(storage, 1, command, args);
        if (capacity) message.recv.push_back({memory.addr, capacity, 0});
        CHECK_EQ(send_msg(wire, fsp, message), 0u);
        return reply_of(wire);
    };
    reply = storage_call(4, {});
    CHECK_EQ(result_of(reply, 16), 0u);
    const auto image_size = at64(reply.msg.raw, 32);
    REQUIRE(image_size > 0x200);
    CHECK_EQ(result_of(storage_call(0, pack(int64_t{0}, int64_t{0x50}), 0x50), 16), 0u);
    const std::vector<uint8_t> header(out, out + 0x50);
    CHECK_EQ(at64(header, 0), uint64_t{0x50});
    const auto file_table = at64(header, 0x38), data_partition = at64(header, 0x48);
    REQUIRE(file_table < image_size);
    CHECK_EQ(result_of(storage_call(0, pack(static_cast<int64_t>(file_table), int64_t{0x2b}), 0x2b), 16), 0u);
    const std::vector<uint8_t> entry(out, out + 0x2b);
    CHECK_EQ(at32(entry, 0x1c), 11u);
    CHECK(std::memcmp(out + 0x20, "payload.bin", 11) == 0);
    CHECK_EQ(at64(entry, 0x10), static_cast<uint64_t>(payload.size()));
    const auto file_offset = data_partition + at64(entry, 8);
    const auto read_args = pack(static_cast<int64_t>(file_offset), static_cast<int64_t>(payload.size()));
    std::memset(out, 0xcc, 0x1000);
    CHECK_EQ(result_of(storage_call(0, read_args, payload.size()), 16), 0u);
    CHECK(std::memcmp(out, payload.data(), payload.size()) == 0);
    CHECK_EQ(out[payload.size()], uint8_t{0xcc});
    CHECK(result_of(storage_call(0, {}, 0x50), 16) != 0u);
    CHECK(result_of(storage_call(0, pack(int64_t{-1}, int64_t{1}), 1), 16) != 0u);
    CHECK(result_of(storage_call(0, pack(static_cast<int64_t>(image_size), int64_t{1}), 1), 16) != 0u);
    CHECK(result_of(storage_call(0, read_args, payload.size() - 1), 16) != 0u);
    CHECK(result_of(storage_call(1, read_args), 16) != 0u);
    CHECK(result_of(storage_call(3, pack(int64_t{0})), 16) != 0u);
    CHECK(result_of(storage_call(5, {}), 16) != 0u);
    CHECK_EQ(context_bytes(source), payload);
    context_file(source, "");
    CHECK(result_of(storage_call(0, read_args, payload.size()), 16) != 0u);
}

NXTEST(error_context_retains_initial_and_incremental_payload_across_reopen) {
    fresh();
    ContextDirectory directory;
    if (directory.root.empty()) return;
    GuestPage memory;
    CHECK(memory.addr != 0);
    CHECK(nxrt::services::register_error_context_service(directory.path()));
    const uint32_t writer = connect("ectx:aw"), registration = registrar(writer);
    const std::string initial = "original non-game diagnostic", next = "incremental diagnostic";
    std::memcpy(reinterpret_cast<void*>(memory.addr), initial.data(), initial.size());
    auto reply = submit_context(registration, 0, pack(uint32_t{0x2345}), memory.addr, initial.size());
    CHECK_EQ(result_of(reply), 0u);
    const uint32_t descriptor = at32(reply.msg.raw, 16);
    CHECK_EQ(descriptor, 1u);
    std::memset(reinterpret_cast<void*>(memory.addr), 0xee, initial.size());
    nxrt::svc_init();
    Ctx close{};
    close.x[0] = registration;
    nxrt::svc_dispatch(&close, 0x16);
    CHECK_EQ(close.x[0], 0u);
    close.x[0] = registration;
    nxrt::svc_dispatch(&close, 0x16);
    CHECK_EQ(close.x[0], uint64_t{nxrt::kernel::kInvalidHandle});
    CHECK(context_bytes(directory.record(descriptor)).find(initial) != std::string::npos);
    std::memcpy(reinterpret_cast<void*>(memory.addr), next.data(), next.size());
    reply = submit_context(writer, 1, pack(descriptor, uint32_t{0x2345}, uint32_t{0x3456}), memory.addr, next.size());
    CHECK_EQ(result_of(reply), 0u);
    const auto retained = context_bytes(directory.record(descriptor));
    CHECK(retained.find(initial) < retained.find(next));
    CHECK(retained.find(next) != std::string::npos);
    std::memset(reinterpret_cast<void*>(memory.addr), 0xdd, next.size());
    fresh();
    CHECK(nxrt::services::register_error_context_service(directory.path()));
    CHECK_EQ(context_bytes(directory.record(descriptor)), retained);
    const uint32_t reopened = connect("ectx:aw");
    reply = submit_context(reopened, 1, pack(descriptor, uint32_t{0x3456}, uint32_t{0x4567}), memory.addr, 0);
    CHECK_EQ(result_of(reply), 0u);
    const auto second = registrar(reopened);
    reply = submit_context(second, 0, pack(uint32_t{0x2345}), memory.addr, 0);
    CHECK_EQ(result_of(reply), 0u);
    CHECK_EQ(at32(reply.msg.raw, 16), 2u);
}

NXTEST(error_context_rejects_bad_wire_budget_and_failed_publication_without_data_loss) {
    fresh();
    ContextDirectory directory;
    if (directory.root.empty()) return;
    GuestPage memory;
    CHECK(nxrt::services::register_error_context_service(directory.path()));
    const auto writer = connect("ectx:aw"), registration = registrar(writer);
    Buf missing_buffer;
    CHECK_EQ(send_msg(missing_buffer, registration, cmif(0)), 0u);
    auto reply = reply_of(missing_buffer);
    CHECK_EQ(result_of(reply), nxrt::kernel::kInvalidCombination);
    reply = submit_context(registration, 0, pack(uint32_t{7}), memory.addr, 64 * 1024 * 1024 + 1);
    CHECK_EQ(result_of(reply), nxrt::kernel::kOutOfResource);
    reply = submit_context(registration, 0, pack(uint32_t{7}), memory.addr, 0);
    CHECK_EQ(result_of(reply), 0u);
    reply = submit_context(registration, 0, pack(uint32_t{7}), memory.addr, 0);
    CHECK_EQ(result_of(reply), nxrt::kernel::kInvalidState);
    const auto retained = context_bytes(directory.record(1));
    reply = submit_context(writer, 1, pack(uint32_t{1}, uint32_t{8}, uint32_t{9}), memory.addr, 0);
    CHECK_EQ(result_of(reply), nxrt::kernel::kInvalidState);
    CHECK(!nxrt::services::register_error_context_service(directory.path())); // A live writer owns the directory lock.
    context_file(directory.record(2), "unexpected existing data");
    const auto second = registrar(writer);
    reply = submit_context(second, 0, pack(uint32_t{7}), memory.addr, 0);
    CHECK(result_of(reply) != 0u);
    CHECK_EQ(context_bytes(directory.record(2)), std::string("unexpected existing data"));
    CHECK_EQ(context_bytes(directory.record(1)), retained);
}

NXTEST(error_context_unknown_version_or_corruption_is_never_reset) {
    fresh();
    ContextDirectory directory;
    if (directory.root.empty()) return;
    GuestPage memory;
    CHECK(nxrt::services::register_error_context_service(directory.path()));
    const auto registration = registrar(connect("ectx:aw"));
    CHECK_EQ(result_of(submit_context(registration, 0, pack(uint32_t{7}), memory.addr, 0)), 0u);
    fresh();
    const auto manifest = directory.root / "registry" / "format";
    const auto original = context_bytes(manifest);
    auto unknown = original;
    unknown[8] = 2;
    context_file(manifest, unknown);
    CHECK(!nxrt::services::register_error_context_service(directory.path()));
    CHECK_EQ(context_bytes(manifest), unknown);
    context_file(manifest, original);
    auto corrupt = context_bytes(directory.record(1));
    corrupt.back() ^= 1;
    context_file(directory.record(1), corrupt);
    CHECK(!nxrt::services::register_error_context_service(directory.path()));
    CHECK_EQ(context_bytes(directory.record(1)), corrupt);
}

NXTEST(error_context_finite_slots_are_not_recycled) {
    fresh();
    ContextDirectory directory;
    if (directory.root.empty()) return;
    GuestPage memory;
    CHECK(nxrt::services::register_error_context_service(directory.path()));
    const auto writer = connect("ectx:aw");
    for (uint32_t expected = 1; expected <= 511; ++expected) {
        const auto registration = registrar(writer);
        const auto reply = submit_context(registration, 0, pack(uint32_t{7}), memory.addr, 0);
        CHECK_EQ(result_of(reply), 0u);
        CHECK_EQ(at32(reply.msg.raw, 16), expected);
        nxrt::kernel::handle_close(registration);
    }
    auto reply = submit_context(registrar(writer), 0, pack(uint32_t{7}), memory.addr, 0);
    CHECK_EQ(result_of(reply), nxrt::kernel::kOutOfResource);
    fresh();
    CHECK(nxrt::services::register_error_context_service(directory.path()));
    reply = submit_context(registrar(connect("ectx:aw")), 0, pack(uint32_t{7}), memory.addr, 0);
    CHECK_EQ(result_of(reply), nxrt::kernel::kOutOfResource);
}

NXTEST(parental_control_factory_initializes_without_fake_policy_controls) {
    fresh();
    nxrt::services::register_parental_control_service();
    CHECK(!nxrt::ipc::has_service("bsd:u"));
    CHECK(!nxrt::ipc::has_service("ssl"));
    for (const char* name : {"pctl", "pctl:s", "pctl:r", "pctl:a"}) {
        const auto factory = get_service(connect("sm:"), name);
        Buf wire;
        CHECK_EQ(send_msg(wire, factory, cmif(1, pack(uint64_t{0}))), 0u);
        auto reply = reply_of(wire);
        REQUIRE(reply.msg.move.size() == 1);
        const auto object = reply.msg.move[0];
        CHECK_EQ(send_msg(wire, object, cmif(1)), 0u);
        CHECK_EQ(result_of(reply_of(wire)), 0u);
        CHECK_EQ(send_msg(wire, object, cmif(1033, pack(uint32_t{1}))), 0u);
        CHECK_EQ(result_of(reply_of(wire)), nxrt::kernel::kStubService);
    }
}

NXTEST(posix_time_user_uses_real_clocks_and_shared_context_without_write_rights) {
    fresh();
    nxrt::config_set("time", "zone", "unsupported-zone");
    CHECK(!nxrt::services::register_time_user_service());
    CHECK(!nxrt::ipc::has_service("time:u"));
    nxrt::config_set("time", "zone", "UTC");
    REQUIRE(nxrt::services::register_time_user_service());
    CHECK(!nxrt::ipc::has_service("time:a"));
    GuestPage memory;
    REQUIRE(memory.addr != 0);
    const auto service = get_service(connect("sm:"), "time:u");
    auto invoke = [](uint32_t object, uint32_t command, const std::vector<uint8_t>& args = {}) {
        Buf wire;
        CHECK_EQ(send_msg(wire, object, cmif(command, args)), 0u);
        return reply_of(wire);
    };
    auto read_i64 = [](const Reply& reply, size_t offset) {
        int64_t value = 0;
        if (reply.msg.raw.size() >= offset + sizeof(value))
            std::memcpy(&value, reply.msg.raw.data() + offset, sizeof(value));
        else
            CHECK(false);
        return value;
    };
    auto clock_reply = invoke(service, 0);
    REQUIRE(clock_reply.msg.move.size() == 1);
    const auto clock = clock_reply.msg.move[0];
    const auto unix_now = [] {
        return std::chrono::duration_cast<std::chrono::seconds>(
            std::chrono::system_clock::now().time_since_epoch()).count();
    };
    const auto before = unix_now();
    auto now = invoke(clock, 0);
    CHECK_EQ(result_of(now), 0u);
    const auto current = read_i64(now, 16);
    CHECK(current >= before && current <= unix_now());
    CHECK_EQ(result_of(invoke(clock, 1, pack(int64_t{0}))), nxrt::services::res(116, 1));

    auto steady_reply = invoke(service, 2);
    REQUIRE(steady_reply.msg.move.size() == 1);
    const auto steady = steady_reply.msg.move[0];
    const auto point = invoke(steady, 0);
    const auto later = invoke(steady, 0);
    CHECK_EQ(result_of(point), 0u);
    CHECK(read_i64(later, 16) >= read_i64(point, 16));
    const auto context = invoke(clock, 2);
    REQUIRE(context.msg.raw.size() >= 48);
    REQUIRE(point.msg.raw.size() >= 40);
    CHECK(std::equal(context.msg.raw.begin() + 32, context.msg.raw.begin() + 48,
                     point.msg.raw.begin() + 24));
    CHECK(read_i64(context, 16) + read_i64(context, 24) >= before);

    const auto shared_reply = invoke(service, 20);
    CHECK_EQ(result_of(shared_reply), 0u);
    REQUIRE(shared_reply.msg.copy.size() == 1);
    const auto shared = nxrt::kernel::handle_as<nxrt::kernel::KSharedMemory>(
        shared_reply.msg.copy[0]);
    REQUIRE(shared && shared->host);
    CHECK_EQ(shared->size, 0x1000u);
    const auto* bytes = reinterpret_cast<const uint8_t*>(shared->host);
    uint32_t index = 0;
    std::memcpy(&index, bytes, sizeof index);
    const auto* source = bytes + 8 + (index & 1) * 0x18 + 8;
    CHECK(std::equal(source, source + 16, point.msg.raw.begin() + 24));
    nxrt::svc_init();
    Ctx mapping{};
    const auto view = nxrt::mem::layout().alias_base + 0x200000;
    mapping.x[0] = shared_reply.msg.copy[0];
    mapping.x[1] = view;
    mapping.x[2] = shared->size;
    mapping.x[3] = 3;
    nxrt::svc_dispatch(&mapping, 0x13);
    CHECK_EQ(mapping.x[0], nxrt::kernel::kInvalidPermission);
    mapping.x[0] = shared_reply.msg.copy[0];
    mapping.x[3] = 1;
    nxrt::svc_dispatch(&mapping, 0x13);
    CHECK_EQ(mapping.x[0], 0u);
    CHECK(std::memcmp(reinterpret_cast<const void*>(view), bytes, shared->size) == 0);
    CHECK_EQ(nxrt::mem::vm_query(view).perm, 1u);
    mapping.x[0] = shared_reply.msg.copy[0];
    nxrt::svc_dispatch(&mapping, 0x14);
    CHECK_EQ(mapping.x[0], 0u);

    auto timezone_reply = invoke(service, 3);
    REQUIRE(timezone_reply.msg.move.size() == 1);
    const auto location = invoke(timezone_reply.msg.move[0], 0);
    CHECK_EQ(result_of(location), 0u);
    REQUIRE(location.msg.raw.size() >= 20);
    CHECK(std::memcmp(location.msg.raw.data() + 16, "UTC", 4) == 0);
    nxrt::config_clear();
}

NXTEST(posix_shared_memory_views_are_coherent_owned_and_independently_unmapped) {
    fresh();
    GuestPage memory;
    REQUIRE(memory.addr != 0);
    nxrt::services::ServiceSharedMemory object(0x1000, "coherence");
    nxrt::services::ServiceSharedMemory other(0x1000, "other-object");
    REQUIRE(object.ok() && other.ok());
    const auto handle = object.new_handle(), wrong_handle = other.new_handle();
    const auto primary = object.host();
    const auto first = nxrt::mem::layout().alias_base + 0x200000, second = first + 0x2000;
    nxrt::svc_init();
    auto call = [](uint32_t svc, uint32_t h, uint64_t address, uint64_t size, uint32_t perm = 0) {
        Ctx context{};
        context.x[0] = h;
        context.x[1] = address;
        context.x[2] = size;
        context.x[3] = perm;
        nxrt::svc_dispatch(&context, svc);
        return context.x[0];
    };
    auto* server = reinterpret_cast<uint32_t*>(primary);
    *server = 7;
    CHECK_EQ(call(0x13, handle, first, 0x1000, 3), 0u);
    CHECK_EQ(call(0x13, handle, second, 0x1000, 1), 0u);
    auto* writer = reinterpret_cast<uint32_t*>(first);
    const auto* reader = reinterpret_cast<const uint32_t*>(second);
    CHECK_EQ(*writer, 7u);
    *server = 11;
    CHECK_EQ(*reader, 11u);
    *writer = 23;
    CHECK_EQ(*server, 23u);
    CHECK_EQ(*reader, 23u);
    CHECK_EQ(object.host(), primary);
    CHECK_EQ(call(0x13, wrong_handle, first, 0x1000, 3), nxrt::kernel::kInvalidMemoryState);
    CHECK_EQ(*writer, 23u);
    CHECK_EQ(call(0x14, wrong_handle, first, 0x1000), nxrt::kernel::kInvalidMemoryState);
    CHECK_EQ(call(0x14, handle, first, 0x2000), nxrt::kernel::kInvalidMemoryState);
    CHECK_EQ(call(0x14, handle, first, 0x1000), 0u);
    CHECK_EQ(nxrt::mem::vm_query(first).state, nxrt::mem::kMemFree);
    *server = 31;
    CHECK_EQ(*reader, 31u);
    CHECK_EQ(call(0x13, handle, first, 0x1000, 3), 0u);
    CHECK_EQ(*writer, 31u);
    CHECK_EQ(call(0x14, handle, first, 0x1000), 0u);
    CHECK_EQ(call(0x14, handle, second, 0x1000), 0u);
    CHECK_EQ(*server, 31u);
}

NXTEST(applet_termination_result_is_owned_process_state_not_an_exit_request) {
    fresh();
    nxrt::services::register_am();
    CHECK(!nxrt::services::amctl::termination_result().has_value());
    const auto factory = get_service(connect("sm:"), "appletOE");
    Buf wire;
    CHECK_EQ(send_msg(wire, factory, cmif(0)), 0u);
    auto reply = reply_of(wire);
    REQUIRE(reply.msg.move.size() == 1);
    const auto proxy = reply.msg.move[0];
    CHECK_EQ(send_msg(wire, proxy, cmif(20)), 0u);
    reply = reply_of(wire);
    REQUIRE(reply.msg.move.size() == 1);
    const auto functions = reply.msg.move[0];
    for (const uint32_t result : {0x8100207bu, 0u}) {
        CHECK_EQ(send_msg(wire, functions, cmif(22, pack(result))), 0u);
        CHECK_EQ(result_of(reply_of(wire)), 0u);
        const auto retained = nxrt::services::amctl::termination_result();
        REQUIRE(retained.has_value());
        CHECK_EQ(*retained, result);
    }
    nxrt::kernel::handle_close(functions);
    nxrt::kernel::handle_close(proxy);
    nxrt::kernel::handle_close(factory);
    CHECK(nxrt::services::amctl::termination_result() == 0u);
}

NXTEST(posix_applet_does_not_hand_out_a_dummy_graphics_supervisor) {
    fresh();
    nxrt::services::register_am();
    const auto factory = get_service(connect("sm:"), "appletOE");
    Buf wire;
    CHECK_EQ(send_msg(wire, factory, cmif(0)), 0u);
    auto reply = reply_of(wire);
    REQUIRE(reply.msg.move.size() == 1);
    const auto proxy = reply.msg.move[0];
    CHECK_EQ(send_msg(wire, proxy, cmif(1)), 0u);
    reply = reply_of(wire);
    REQUIRE(reply.msg.move.size() == 1);
    const auto controller = reply.msg.move[0];
    const auto handles = nxrt::kernel::handle_count();
    CHECK_EQ(send_msg(wire, controller, cmif(2000)), 0u);
    reply = reply_of(wire);
    CHECK_EQ(result_of(reply), nxrt::kernel::kNotImplemented);
    CHECK(reply.msg.copy.empty() && reply.msg.move.empty());
    CHECK_EQ(nxrt::kernel::handle_count(), handles);
}

NXTEST(posix_restart_message_subscription_controls_actual_resume_notifications) {
    fresh();
    nxrt::nxmodules_clear();
    struct Cleanup {
        ~Cleanup() {
            nxrt::services::am_reset();
            nxrt::nxmodules_clear();
        }
    } cleanup;
    NxModule module{};
    module.name = "resume-notification-fixture";
    module.base = 0x100000;
    module.text_end = module.base + 4;
    REQUIRE(nxrt::nxmodule_register(nullptr, &module, nxrt::kAbiVersion, 1).ok());
    nxrt::services::register_am();
    const auto factory = get_service(connect("sm:"), "appletOE");
    Buf wire;
    auto invoke = [&](uint32_t handle, uint32_t command, const std::vector<uint8_t>& payload = {}) {
        CHECK_EQ(send_msg(wire, handle, cmif(command, payload)), 0u);
        return reply_of(wire);
    };
    auto reply = invoke(factory, 0);
    REQUIRE(reply.msg.move.size() == 1);
    const auto proxy = reply.msg.move[0];
    reply = invoke(proxy, 1);
    REQUIRE(reply.msg.move.size() == 1);
    const auto controller = reply.msg.move[0];
    reply = invoke(proxy, 0);
    REQUIRE(reply.msg.move.size() == 1);
    const auto getter = reply.msg.move[0];
    auto messages = [&] {
        std::vector<uint32_t> values;
        for (unsigned n = 0; n < 16; ++n) {
            const auto response = invoke(getter, 1);
            const auto result = result_of(response);
            if (result == 0x680) return values;
            CHECK_EQ(result, 0u);
            if (result != 0) return values;
            values.push_back(at32(response.msg.raw, 16));
        }
        CHECK_MSG(false, "applet message queue did not drain");
        return values;
    };
    auto resume = [&] {
        nxrt::services::amctl::set_host_state(false, false, false);
        nxrt::services::amctl::set_host_state(true, true, true);
    };
    nxrt::services::amctl::set_host_state(true, true, true);
    CHECK_EQ(result_of(invoke(controller, 13, pack(uint8_t{0}, uint8_t{0}, uint8_t{1}))), 0u);
    messages();
    resume();
    CHECK(messages() == std::vector<uint32_t>({15, 15}));
    CHECK_EQ(result_of(invoke(controller, 14, pack(uint8_t{1}))), 0u);
    CHECK(messages().empty());
    resume();
    CHECK(messages() == std::vector<uint32_t>({15, 15, 16}));
    nxrt::services::amctl::set_host_state(true, true, true);
    CHECK(messages().empty());
    CHECK_EQ(result_of(invoke(controller, 14, pack(uint8_t{2}))), nxrt::kernel::kInvalidCombination);
    resume();
    CHECK(messages() == std::vector<uint32_t>({15, 15, 16}));
    CHECK_EQ(result_of(invoke(controller, 14, pack(uint8_t{0}))), 0u);
    resume();
    CHECK(messages() == std::vector<uint32_t>({15, 15}));
    CHECK_EQ(result_of(invoke(controller, 14, pack(uint8_t{1}))), 0u);
    nxrt::services::am_reset();
    nxrt::services::amctl::set_host_state(true, true, true);
    CHECK_EQ(result_of(invoke(controller, 13, pack(uint8_t{0}, uint8_t{0}, uint8_t{1}))), 0u);
    messages();
    resume();
    CHECK(messages() == std::vector<uint32_t>({15, 15}));
}

NXTEST(posix_applet_exit_commands_refuse_missing_termination_provider) {
    fresh();
    nxrt::services::register_am();
    const auto factory = get_service(connect("sm:"), "appletOE");
    Buf wire;
    CHECK_EQ(send_msg(wire, factory, cmif(0)), 0u);
    auto reply = reply_of(wire);
    REQUIRE(reply.msg.move.size() == 1);
    CHECK_EQ(send_msg(wire, reply.msg.move[0], cmif(1)), 0u);
    reply = reply_of(wire);
    REQUIRE(reply.msg.move.size() == 1);
    const auto controller = reply.msg.move[0];
    for (uint32_t command : {0u, 1u, 2u}) {
        CHECK_EQ(send_msg(wire, controller, cmif(command)), 0u);
        CHECK_EQ(result_of(reply_of(wire)), nxrt::kernel::kNotImplemented);
    }
}

NXTEST(posix_language_settings_bound_writes_and_refuse_unbacked_settings) {
    fresh();
    REQUIRE(nxrt::services::register_language_settings_service());
    CHECK(!nxrt::ipc::has_service("set:sys"));
    const auto sm = connect("sm:");
    const auto settings = get_service(sm, "set");
    GuestPage page;
    REQUIRE(page.addr);
    auto invoke = [&](uint32_t method, const std::vector<uint8_t>& args, uint64_t address, uint64_t size) {
        Buf wire;
        auto msg = cmif(method, args);
        if (size) msg.recv.push_back(BufDesc{address, size, 0});
        CHECK_EQ(send_msg(wire, settings, msg), 0u);
        return reply_of(wire);
    };
    auto* data = reinterpret_cast<uint8_t*>(page.addr);
    for (uint32_t command : {1u, 5u}) {
        std::memset(data, 0xcc, 0x1000);
        const auto reply = invoke(command, {}, page.addr, 18 * 8);
        CHECK_EQ(result_of(reply), 0u);
        const uint32_t count = command == 1 ? 15 : 18;
        CHECK_EQ(at32(reply.msg.raw, 16), count);
        for (uint32_t i = 0; i < count; ++i) {
            uint64_t actual = 0;
            std::memcpy(&actual, data + i * 8, 8);
            CHECK_EQ(actual, nxrt::services::language_code_u64(static_cast<nxrt::services::Language>(i)));
        }
        CHECK_EQ(data[count * 8], 0xccu);
    }
    std::memset(data, 0xcc, 0x1000);
    const auto partial = invoke(5, {}, page.addr, 3 * 8 + 3);
    CHECK_EQ(result_of(partial), 0u);
    CHECK_EQ(at32(partial.msg.raw, 16), 3u);
    CHECK_EQ(data[24], 0xccu);
    CHECK_EQ(at32(invoke(5, {}, 0, 0).msg.raw, 16), 0u);
    CHECK_EQ(result_of(invoke(5, {}, nxrt::mem::kGuestVaEnd - 0x1000, 8)), nxrt::kernel::kInvalidAddress);
    REQUIRE(nxrt::mem::protect(page.addr, 0x1000, nxrt::mem::Prot::R));
    const auto readonly = result_of(invoke(5, {}, page.addr, 8));
    REQUIRE(nxrt::mem::protect(page.addr, 0x1000, nxrt::mem::Prot::RW));
    CHECK_EQ(readonly, nxrt::kernel::kInvalidAddress);
    CHECK_EQ(result_of(invoke(2, pack(uint32_t{18}), 0, 0)), nxrt::services::res(105, 625));
    const auto session = nxrt::kernel::handle_as<nxrt::ipc::KSession>(settings);
    REQUIRE(session && session->svc);
    Request truncated;
    truncated.cmd = 2;
    Response response;
    CHECK_EQ(session->svc->handle(truncated, response), nxrt::kernel::kInvalidSize);
    const auto handles = nxrt::kernel::handle_count();
    const auto unavailable = invoke(10, {}, page.addr, 0x100);
    CHECK_EQ(result_of(unavailable), kStub);
    CHECK(unavailable.msg.copy.empty() && unavailable.msg.move.empty());
    CHECK_EQ(nxrt::kernel::handle_count(), handles);
}

namespace {
struct AppletWire {
    uint32_t proxy = 0, self = 0, common = 0, functions = 0, apm = 0, system = 0, session = 0;
    Reply call(uint32_t handle, uint32_t command, const std::vector<uint8_t>& args = {}) {
        Buf wire;
        CHECK_EQ(send_msg(wire, handle, cmif(command, args)), 0u);
        return reply_of(wire);
    }
    uint32_t sub(uint32_t handle, uint32_t command) {
        const auto reply = call(handle, command);
        CHECK_EQ(result_of(reply), 0u);
        CHECK(reply.msg.move.size() == 1);
        return reply.msg.move.size() == 1 ? reply.msg.move[0] : 0;
    }
    AppletWire() {
        fresh();
        nxrt::services::am_reset();
        nxrt::services::register_am();
        nxrt::services::register_power_service();
        const auto sm = connect("sm:");
        proxy = sub(get_service(sm, "appletOE"), 0);
        self = sub(proxy, 1);
        common = sub(proxy, 0);
        functions = sub(proxy, 20);
        apm = get_service(sm, "apm");
        system = get_service(sm, "apm:sys");
        session = sub(apm, 0);
    }
    ~AppletWire() { nxrt::services::am_reset(); }
    std::vector<uint32_t> messages() {
        std::vector<uint32_t> result;
        for (unsigned n = 0; n < 32; ++n) {
            const auto reply = call(common, 1);
            if (result_of(reply) == 0x680) return result;
            CHECK_EQ(result_of(reply), 0u);
            result.push_back(at32(reply.msg.raw, 16));
        }
        CHECK_MSG(false, "applet message queue failed to drain");
        return result;
    }
};
}

NXTEST(posix_performance_requests_are_shared_observable_and_restore_base_profiles) {
    AppletWire a;
    nxrt::services::amctl::set_docked(false);
    auto value = [&](uint32_t h, uint32_t command, const std::vector<uint8_t>& args = {}) {
        const auto reply = a.call(h, command, args);
        CHECK_EQ(result_of(reply), 0u);
        return at32(reply.msg.raw, 16);
    };
    auto success = [&](uint32_t h, uint32_t command, const std::vector<uint8_t>& args = {}) {
        CHECK_EQ(result_of(a.call(h, command, args)), 0u);
    };
    success(a.session, 0, pack(uint32_t{0}, uint32_t{0x20005}));
    success(a.session, 0, pack(uint32_t{1}, uint32_t{0x10001}));
    CHECK_EQ(value(a.common, 91), 0x20005u);
    CHECK_EQ(value(a.system, 7), 0x20005u);
    success(a.common, 66, pack(uint32_t{1}));
    CHECK_EQ(value(a.common, 6), 0u); // CPU boost does not change Normal/Boost operation mode.
    CHECK_EQ(value(a.common, 91), 0x9222000au);
    CHECK_EQ(value(a.system, 7), 0x9222000au);
    CHECK_EQ(value(a.session, 1, pack(uint32_t{0})), 0x9222000au);
    CHECK_EQ(value(a.session, 1, pack(uint32_t{1})), 0x92220009u);
    success(a.common, 66, pack(uint32_t{2}));
    CHECK_EQ(value(a.common, 91), 0x9222000cu);
    CHECK_EQ(value(a.system, 7), 0x9222000cu);
    success(a.system, 6, pack(uint32_t{2}));
    CHECK_EQ(value(a.common, 91), 0x9222000cu);
    CHECK_EQ(value(a.session, 1, pack(uint32_t{1})), 0x9222000bu);
    CHECK_EQ(result_of(a.call(a.common, 66, pack(uint32_t{3}))), nxrt::kernel::kInvalidCombination);
    const auto common = nxrt::kernel::handle_as<nxrt::ipc::KSession>(a.common);
    REQUIRE(common && common->svc);
    Request truncated;
    truncated.cmd = 66;
    Response output;
    CHECK_EQ(common->svc->handle(truncated, output), nxrt::kernel::kInvalidCombination);
    CHECK_EQ(value(a.system, 7), 0x9222000cu);
    success(a.common, 67);
    CHECK_EQ(value(a.common, 91), 0x20005u);
    CHECK_EQ(value(a.session, 1, pack(uint32_t{1})), 0x10001u);
    CHECK_EQ(result_of(a.call(a.session, 0, pack(uint32_t{0}, uint32_t{0xdeadbeef}))), 0x294u);
    CHECK_EQ(result_of(a.call(a.session, 0, pack(uint32_t{0}))), 0x294u);
    CHECK_EQ(result_of(a.call(a.session, 1, pack(uint32_t{2}))), 0x294u);
    CHECK_EQ(result_of(a.call(a.system, 6, pack(uint32_t{3}))), 0x294u);
    CHECK_EQ(value(a.system, 7), 0x20005u);
    success(a.session, 2, pack(uint8_t{1}));
    CHECK_EQ(value(a.apm, 6) & 0xffu, 1u);
    CHECK_EQ(result_of(a.call(a.session, 2, pack(uint8_t{2}))), 0x294u);
    CHECK_EQ(value(a.apm, 6) & 0xffu, 1u);
    success(a.system, 0, pack(uint32_t{1}));
    CHECK_EQ(value(a.common, 6), 1u);
    CHECK_EQ(value(a.apm, 1), 1u);
    CHECK_EQ(value(a.system, 7), 0x10001u);
    CHECK(!nxrt::services::amctl::application_running());
    success(a.functions, 40);
    CHECK(nxrt::services::amctl::application_running());
    nxrt::services::am_reset();
    CHECK(!nxrt::services::amctl::application_running());
    CHECK_EQ(value(a.session, 1, pack(uint32_t{0})), 0x20003u);
    CHECK_EQ(value(a.session, 1, pack(uint32_t{1})), 0x20004u);
    CHECK_EQ(value(a.apm, 6) & 0xffu, 0u);
    CHECK(!nxrt::ipc::has_service("psm"));
}

NXTEST(posix_performance_notifications_and_events_follow_actual_transitions) {
    AppletWire a;
    nxrt::services::amctl::set_docked(false);
    auto success = [&](uint32_t h, uint32_t command, const std::vector<uint8_t>& args = {}) {
        const auto reply = a.call(h, command, args);
        CHECK_EQ(result_of(reply), 0u);
        return reply;
    };
    auto event = [&](const Reply& reply) {
        CHECK(reply.msg.copy.size() == 1);
        return reply.msg.copy.empty() ? std::shared_ptr<nxrt::kernel::KEvent>{} :
            nxrt::kernel::handle_as<nxrt::kernel::KEvent>(reply.msg.copy[0]);
    };
    auto resolution = event(success(a.common, 61));
    REQUIRE(resolution);
    resolution->state->signaled = false;
    a.messages();
    success(a.self, 11, pack(uint8_t{1}));
    success(a.self, 12, pack(uint8_t{1}));
    CHECK_EQ(result_of(a.call(a.common, 90, pack(uint8_t{1}))), nxrt::kernel::kNotImplemented);
    success(a.common, 66, pack(uint32_t{1}));
    CHECK(a.messages().empty());
    success(a.common, 66, pack(uint32_t{1}));
    CHECK(a.messages().empty());
    CHECK_EQ(result_of(a.call(a.common, 90, pack(uint8_t{2}))), nxrt::kernel::kInvalidCombination);
    success(a.common, 67);
    CHECK(a.messages().empty());
    success(a.common, 90, pack(uint8_t{0}));
    success(a.common, 66, pack(uint32_t{1}));
    CHECK(a.messages().empty());
    nxrt::services::amctl::set_docked(true);
    CHECK(a.messages() == std::vector<uint32_t>({30, 31}));
    CHECK(resolution->signaled());
    nxrt::services::amctl::set_docked(true);
    CHECK(a.messages().empty());
    CHECK_EQ(result_of(a.call(a.self, 11, pack(uint8_t{2}))), nxrt::kernel::kInvalidCombination);
    const auto self = nxrt::kernel::handle_as<nxrt::ipc::KSession>(a.self);
    REQUIRE(self && self->svc);
    Request truncated;
    truncated.cmd = 12;
    Response output;
    CHECK_EQ(self->svc->handle(truncated, output), nxrt::kernel::kInvalidCombination);
    nxrt::services::amctl::set_docked(false);
    CHECK(a.messages() == std::vector<uint32_t>({30, 31}));
    success(a.system, 0, pack(uint32_t{1}));
    CHECK(a.messages() == std::vector<uint32_t>({31}));
    success(a.system, 0, pack(uint32_t{1}));
    CHECK(a.messages().empty());
    nxrt::services::amctl::set_docked(true);
    CHECK(a.messages() == std::vector<uint32_t>({30}));
    success(a.self, 11, pack(uint8_t{0}));
    success(a.self, 12, pack(uint8_t{0}));
    nxrt::services::amctl::set_docked(false);
    CHECK(a.messages().empty());
    success(a.common, 130);
    success(a.common, 130);
    CHECK(a.messages() == std::vector<uint32_t>({95}));
}

NXTEST(posix_operation_mode_cache_event_is_manual_shared_and_tracks_real_transitions) {
    AppletWire a;
    nxrt::svc_init();
    nxrt::svc_register_sync_group();
    auto event = [&] {
        const auto reply = a.call(a.functions, 210);
        CHECK_EQ(result_of(reply), 0u);
        CHECK(reply.msg.copy.size() == 1 && reply.msg.move.empty());
        return reply.msg.copy.empty() ? 0u : reply.msg.copy[0];
    };
    auto mode = [&] { return at32(a.call(a.common, 5).msg.raw, 16) & 0xffu; };
    auto reset = [&](uint32_t handle) {
        ::Ctx c{};
        c.x[0] = handle;
        nxrt::svc_dispatch(&c, 0x17);
        CHECK_EQ(c.x[0], uint64_t{0});
    };
    const uint32_t first = event(), second = event();
    auto one = nxrt::kernel::handle_as<nxrt::kernel::KEvent>(first);
    auto two = nxrt::kernel::handle_as<nxrt::kernel::KEvent>(second);
    REQUIRE(one && two);
    CHECK(!one->writable && !two->writable && !one->signaled() && !two->signaled());
    const uint32_t initial = mode();
    a.messages();
    nxrt::services::amctl::set_docked(!initial);
    CHECK(one->signaled() && two->signaled());
    CHECK_EQ(mode(), 1u - initial);
    CHECK(one->signaled()); // Reading the mode does not acknowledge the manual event.
    CHECK(a.messages().empty()); // Refresh does not require the separate message subscription.
    reset(first);
    CHECK(!one->signaled() && !two->signaled());
    nxrt::services::amctl::set_docked(!initial);
    CHECK(!two->signaled());
    nxrt::kernel::handle_close(first);
    CHECK_EQ(result_of(a.call(a.self, 11, pack(uint8_t{1}))), 0u);
    CHECK_EQ(result_of(a.call(a.self, 12, pack(uint8_t{1}))), 0u);
    nxrt::services::amctl::set_docked(initial);
    CHECK(two->signaled());
    CHECK(a.messages() == std::vector<uint32_t>({30, 31}));
    reset(second);
    nxrt::services::am_reset();
    const uint32_t next_handle = event();
    auto next = nxrt::kernel::handle_as<nxrt::kernel::KEvent>(next_handle);
    REQUIRE(next && !next->signaled());
    nxrt::services::amctl::set_docked(!mode());
    CHECK(next->signaled() && !two->signaled());
}

NXTEST(posix_performance_functions_share_the_overclock_request_and_use_boolean_payloads) {
    AppletWire a;
    const auto performance = a.sub(a.proxy, 40);
    auto enabled = [&] {
        const auto reply = a.call(performance, 0);
        CHECK_EQ(result_of(reply), 0u);
        CHECK(reply.msg.copy.empty() && reply.msg.move.empty());
        return at32(reply.msg.raw, 16) & 0xffu;
    };
    auto apm_enabled = [&] {
        const auto reply = a.call(a.apm, 6);
        CHECK_EQ(result_of(reply), 0u);
        return at32(reply.msg.raw, 16) & 0xffu;
    };
    CHECK_EQ(enabled(), 0u);
    CHECK_EQ(result_of(a.call(performance, 1, pack(uint8_t{1}))), 0u);
    CHECK_EQ(enabled(), 1u);
    CHECK_EQ(apm_enabled(), 1u);
    CHECK_EQ(result_of(a.call(a.session, 2, pack(uint8_t{0}))), 0u);
    CHECK_EQ(enabled(), 0u);
    CHECK_EQ(result_of(a.call(a.session, 2, pack(uint8_t{1}))), 0u);
    CHECK_EQ(enabled(), 1u);
    CHECK_EQ(result_of(a.call(performance, 1, pack(uint8_t{2}))), nxrt::kernel::kInvalidCombination);

    const auto object = nxrt::kernel::handle_as<nxrt::ipc::KSession>(performance);
    REQUIRE(object && object->svc);
    Request request;
    Response response;
    CHECK_EQ(object->svc->handle(request, response), 0u);
    CHECK(response.out == std::vector<uint8_t>{1});
    request.cmd = 1;
    response = {};
    CHECK_EQ(object->svc->handle(request, response), nxrt::kernel::kInvalidCombination);
    CHECK(response.out.empty());
    const auto handles = nxrt::kernel::handle_count();
    const auto unknown = a.call(performance, 2);
    CHECK_EQ(result_of(unknown), kStub);
    CHECK(unknown.msg.copy.empty() && unknown.msg.move.empty());
    CHECK_EQ(nxrt::kernel::handle_count(), handles);
    CHECK_EQ(enabled(), 1u);
    CHECK_EQ(apm_enabled(), 1u);
    nxrt::services::am_reset();
    CHECK_EQ(enabled(), 0u);
}

NXTEST(posix_gpu_error_event_requires_a_source_and_retains_its_own_fault_state) {
    AppletWire a;
    auto fault = std::make_shared<nxrt::services::ServiceEvent>();
    auto bind = [&](const std::shared_ptr<nxrt::services::ServiceEvent>& source) {
        nxrt::services::amctl::set_gpu_error_event_provider([source](uint32_t* handle) -> uint32_t {
            (void)nxrt::services::amctl::docked(); // Provider callbacks may enter AM independently.
            *handle = source->new_handle();
            return *handle ? 0u : nxrt::kernel::kOutOfHandles;
        });
    };
    auto acquire = [&] {
        const auto reply = a.call(a.functions, 130);
        CHECK_EQ(result_of(reply), 0u);
        CHECK(reply.msg.copy.size() == 1 && reply.msg.move.empty());
        return reply.msg.copy.empty() ? 0u : reply.msg.copy[0];
    };
    bind(fault);
    const auto handle = acquire();
    const auto event = nxrt::kernel::handle_as<nxrt::kernel::KEvent>(handle);
    REQUIRE(event && !event->writable);
    CHECK(!event->signaled());
    std::thread producer([fault] { fault->signal(); });
    int32_t index = -1;
    const auto waited = nxrt::kernel::wait_synchronization(&handle, 1, 1000000000, &index);
    producer.join();
    CHECK_EQ(waited, 0u);
    CHECK_EQ(index, 0);
    CHECK(event->signaled());
    const auto late = nxrt::kernel::handle_as<nxrt::kernel::KEvent>(acquire());
    REQUIRE(late);
    CHECK(late->signaled());

    nxrt::services::am_reset();
    const auto count = nxrt::kernel::handle_count();
    const auto absent = a.call(a.functions, 130);
    CHECK_EQ(result_of(absent), nxrt::kernel::kNotImplemented);
    CHECK(absent.msg.copy.empty() && absent.msg.move.empty());
    CHECK_EQ(nxrt::kernel::handle_count(), count);
    auto next = std::make_shared<nxrt::services::ServiceEvent>();
    bind(next);
    const auto next_event = nxrt::kernel::handle_as<nxrt::kernel::KEvent>(acquire());
    REQUIRE(next_event);
    fault->signal();
    CHECK(event->signaled() && !next_event->signaled());
    next->signal();
    CHECK(next_event->signaled());

    const auto before_failure = nxrt::kernel::handle_count();
    nxrt::services::amctl::set_gpu_error_event_provider([](uint32_t*) { return nxrt::kernel::kOutOfHandles; });
    CHECK_EQ(result_of(a.call(a.functions, 130)), nxrt::kernel::kOutOfHandles);
    nxrt::services::amctl::set_gpu_error_event_provider([](uint32_t*) { return 0u; });
    CHECK_EQ(result_of(a.call(a.functions, 130)), nxrt::kernel::kInvalidState);
    nxrt::services::amctl::set_gpu_error_event_provider([](uint32_t* out) {
        auto writable = std::make_shared<nxrt::kernel::KEvent>();
        writable->writable = true;
        *out = nxrt::kernel::handle_add(writable);
        return 0u;
    });
    CHECK_EQ(result_of(a.call(a.functions, 130)), nxrt::kernel::kInvalidState);
    CHECK_EQ(nxrt::kernel::handle_count(), before_failure);
}

NXTEST(posix_graphics_scale_subscription_tracks_real_virtual_policy_transitions) {
    AppletWire a;
    const auto scaling = a.sub(a.proxy, 60);
    auto query = [&] { return at32(a.call(scaling, 10).msg.raw, 16); };
    REQUIRE(nxrt::services::amctl::set_graphics_scale(10) == 0);
    a.messages();
    CHECK_EQ(result_of(a.call(scaling, 1050, pack(uint8_t{1}))), 0u);
    CHECK(a.messages().empty());
    CHECK_EQ(nxrt::services::amctl::set_graphics_scale(20), 0u);
    CHECK_EQ(query(), 20u);
    CHECK_EQ(nxrt::services::amctl::set_graphics_scale(20), 0u);
    const auto changed = a.messages();
    REQUIRE(changed.size() == 1);
    CHECK_EQ(changed[0], 300u);
    CHECK_EQ(result_of(a.call(scaling, 1050, pack(uint8_t{0}))), 0u);
    CHECK_EQ(nxrt::services::amctl::set_graphics_scale(30), 0u);
    CHECK_EQ(query(), 30u);
    CHECK(a.messages().empty());
    CHECK_EQ(result_of(a.call(scaling, 1050, pack(uint8_t{1}))), 0u);
    CHECK_EQ(result_of(a.call(scaling, 1050, pack(uint8_t{2}))), nxrt::kernel::kInvalidCombination);
    CHECK_EQ(nxrt::services::amctl::set_graphics_scale(11), nxrt::kernel::kInvalidCombination);
    CHECK_EQ(query(), 30u);
    CHECK(a.messages().empty());
    const auto session = nxrt::kernel::handle_as<nxrt::ipc::KSession>(scaling);
    REQUIRE(session && session->svc);
    Request req;
    req.cmd = 1050;
    Response rsp;
    CHECK_EQ(session->svc->handle(req, rsp), nxrt::kernel::kInvalidCombination);
    req.cmd = 10;
    CHECK_EQ(session->svc->handle(req, rsp), 0u);
    CHECK_EQ(rsp.out.size(), size_t{12});
    CHECK_EQ(nxrt::services::amctl::set_graphics_scale(10), 0u);
    REQUIRE(a.messages().size() == 1);
    nxrt::services::am_reset();
    a.messages();
    CHECK_EQ(nxrt::services::amctl::set_graphics_scale(20), 0u);
    CHECK(a.messages().empty());
}

NXTEST(posix_capture_sharing_only_accepts_idempotent_disable) {
    AppletWire a;
    const auto session = nxrt::kernel::handle_as<nxrt::ipc::KSession>(a.self);
    REQUIRE(session && session->svc);
    const auto count = nxrt::kernel::handle_count();
    for (uint32_t command : {2100u, 2200u, 2300u, 2400u, 2401u}) {
        CHECK_EQ(result_of(a.call(a.self, command, pack(uint8_t{0}))), 0u);
        CHECK_EQ(result_of(a.call(a.self, command, pack(uint8_t{1}))), nxrt::kernel::kNotImplemented);
        CHECK_EQ(result_of(a.call(a.self, command, pack(uint8_t{2}))), nxrt::kernel::kInvalidCombination);
        Request req;
        req.cmd = command;
        Response rsp;
        CHECK_EQ(session->svc->handle(req, rsp), nxrt::kernel::kInvalidSize);
        const uint8_t disabled = 0;
        req.in = &disabled;
        req.in_size = 1;
        CHECK_EQ(session->svc->handle(req, rsp), 0u);
        CHECK(rsp.out.empty() && rsp.out_copy.empty() && rsp.out_move.empty() && rsp.out_objects.empty());
    }
    CHECK_EQ(result_of(a.call(a.self, 2402, pack(uint8_t{0}, uint8_t{0}))), nxrt::kernel::kNotImplemented);
    CHECK_EQ(nxrt::kernel::handle_count(), count);
}

NXTEST(posix_applet_batch_refuses_missing_producers_without_objects_or_state_changes) {
    AppletWire a;
    const auto count = nxrt::kernel::handle_count();
    auto refused = [&](uint32_t h, uint32_t command, const std::vector<uint8_t>& args = {}) {
        const auto reply = a.call(h, command, args);
        CHECK_EQ(result_of(reply), nxrt::kernel::kNotImplemented);
        CHECK(reply.msg.copy.empty() && reply.msg.move.empty());
        CHECK_EQ(nxrt::kernel::handle_count(), count);
    };
    for (uint32_t command : {10u, 13u, 30u, 31u, 32u, 51u, 53u, 54u, 63u, 110u, 1000u, 1001u})
        refused(a.common, command);
    for (uint32_t command : {40u, 44u, 1000u, 2402u})
        refused(a.self, command);
    for (uint32_t command : {25u, 26u, 37u, 50u, 66u, 100u, 130u, 140u, 141u, 150u, 151u, 160u})
        refused(a.functions, command);
    for (uint32_t command : {1u, 2u, 3u, 4u, 5u}) refused(a.system, command);
    refused(a.system, 1, pack(uint32_t{1}));
    refused(a.self, 10, pack(uint32_t{1}));
    refused(a.self, 62, pack(uint32_t{1}));
    refused(a.self, 68, pack(uint8_t{1}));
    refused(a.self, 100, pack(uint8_t{1}));
    CHECK_EQ(result_of(a.call(a.self, 10, pack(uint32_t{2}))), 0u);
    CHECK_EQ(result_of(a.call(a.self, 62, pack(uint32_t{0}))), 0u);
    CHECK_EQ(result_of(a.call(a.self, 68, pack(uint8_t{0}))), 0u);
    CHECK_EQ(at32(a.call(a.self, 63).msg.raw, 16), 0u);
    CHECK_EQ(at32(a.call(a.self, 69).msg.raw, 16) & 0xffu, 0u);
    CHECK_EQ(at32(a.call(a.functions, 65).msg.raw, 16) & 0xffu, 0u);
}
#endif

NXTEST(sm_register_client_replies_ok) {
    fresh();
    const uint32_t sm = connect("sm:");
    Buf b;
    Message m = cmif(0);
    m.has_pid = true;
    m.pid = 0x1234;
    CHECK_EQ(send_msg(b, sm, m), 0u);
    Reply r = reply_of(b);
    REQUIRE(r.ok);
    CHECK_EQ(r.msg.type, 0);
    CHECK_EQ(at32(r.msg.raw, 0), kSfco);
    CHECK_EQ(result_of(r), 0u);
}

#ifdef _WIN32
NXTEST(sm_unregistered_service_is_a_stub) {
    fresh();
    const uint32_t sm = connect("sm:");
    const uint32_t h = get_service(sm, "set:sys");
    CHECK(h != 0);
    CHECK_MSG(contains(nxrt::ipc::stub_names_requested(), "set:sys"), "set:sys not recorded as a requested stub");
    Buf b;
    CHECK_EQ(send_msg(b, h, cmif(3)), 0u);
    Reply r = reply_of(b);
    CHECK_EQ(result_of(r), kStub);
    bool found = false;
    for (const auto& st : nxrt::ipc::service_stats()) {
        if (st.name != "set:sys") continue;
        found = st.stub && st.requests == 1 && st.unhandled.count(3) && st.unhandled.at(3) == 1;
    }
    CHECK_MSG(found, "service_stats does not count one unhandled command 3 for set:sys");
}
#else
NXTEST(sm_refuses_missing_failed_or_placeholder_providers_without_handles) {
    fresh();
    nxrt::ipc::register_service("stub:svc", [] { return std::make_shared<StubService>("stub:svc"); });
    nxrt::ipc::register_service("null:svc", [] { return std::shared_ptr<Service>{}; });
    const auto sm = connect("sm:");
    const auto handles = nxrt::kernel::handle_count();
    for (const auto& entry : {std::pair{"set:sys", nxrt::kernel::make_result(21, 2)},
                             std::pair{"stub:svc", nxrt::kernel::kNotImplemented},
                             std::pair{"null:svc", nxrt::kernel::kOutOfResource}}) {
        char name[8] = {};
        std::strncpy(name, entry.first, 8);
        Buf wire;
        CHECK_EQ(send_msg(wire, sm, cmif(1, std::vector<uint8_t>(name, name + 8))), 0u);
        const auto reply = reply_of(wire);
        CHECK_EQ(result_of(reply), entry.second);
        CHECK(reply.msg.copy.empty() && reply.msg.move.empty());
        CHECK_EQ(nxrt::kernel::handle_count(), handles);
    }
}
#endif

NXTEST(registered_service_add_returns_sum_and_constant) {
    fresh();
    const uint32_t h = get_service(connect("sm:"), "test:svc");
    REQUIRE(h != 0);
    Buf b;
    CHECK_EQ(send_msg(b, h, cmif(5, pack(uint32_t{40}, uint32_t{2}))), 0u);
    Reply r = reply_of(b);
    REQUIRE(r.ok);
    CHECK_EQ(result_of(r), 0u);
    CHECK_EQ(at32(r.msg.raw, 16), 42u);
    CHECK_EQ(at32(r.msg.raw, 20), 0x89ABCDEFu);
    CHECK_EQ(at32(r.msg.raw, 24), 0x01234567u);
}

NXTEST(buffers_round_trip_through_a_and_b) {
    fresh();
    const uint32_t h = get_service(connect("sm:"), "test:svc");
    REQUIRE(h != 0);
    GuestPage page;
    REQUIRE(page.addr != 0);
    constexpr char src[] = "hello, nxrt";
    constexpr size_t size = sizeof(src) - 1;
    std::memcpy(reinterpret_cast<void*>(page.addr), src, size);
    const uint64_t dst = page.addr + 0x100;
    CHECK(page.addr < kAddr39 && dst < kAddr39);
    Message m = cmif(6);
    m.send.push_back(BufDesc{page.addr, size, 0});
    m.recv.push_back(BufDesc{dst, size, 0});
    Buf b;
    CHECK_EQ(send_msg(b, h, m), 0u);
    Reply r = reply_of(b);
    CHECK_EQ(result_of(r), 0u);
    CHECK(std::string(reinterpret_cast<const char*>(dst), size) == "HELLO, NXRT");
}

NXTEST(real_log_service_opens_logger_and_emits_packet) {
    fresh();
    nxrt::services::register_log_service();
    const uint32_t lm = get_service(connect("sm:"), "lm");
    REQUIRE(lm != 0);
    Buf b;
    CHECK_EQ(send_msg(b, lm, cmif(0, pack(uint64_t{7}))), 0u);
    Reply opened = reply_of(b);
    REQUIRE(opened.ok && opened.msg.move.size() == 1);
    const uint32_t logger = opened.msg.move[0];
    GuestPage page;
    REQUIRE(page.addr != 0);
    auto* packet = reinterpret_cast<uint8_t*>(page.addr);
    std::memset(packet, 0, 0x1000);
    packet[0x10] = 3;   // Head | Tail
    packet[0x12] = 2;   // Warn
    constexpr char text[] = "asset-free logger";
    const uint32_t payload = 2 + sizeof(text) - 1;
    std::memcpy(packet + 0x14, &payload, 4);
    packet[0x18] = 2;   // TextLog chunk
    packet[0x19] = sizeof(text) - 1;
    std::memcpy(packet + 0x1a, text, sizeof(text) - 1);
    Message m = cmif(0);
    m.send.push_back(BufDesc{page.addr, 0x18 + payload, 0});
    std::vector<std::string> lines;
    nxrt::log_set_sink([](nxrt::LogLevel, const char* line, void* user) {
        static_cast<std::vector<std::string>*>(user)->emplace_back(line);
    }, &lines);
    CHECK_EQ(send_msg(b, logger, m), 0u);
    nxrt::log_set_sink(nullptr, nullptr);
    CHECK_EQ(result_of(reply_of(b)), 0u);
    CHECK(std::any_of(lines.begin(), lines.end(), [](const auto& line) {
        return line.find("guestlog") != std::string::npos && line.find("asset-free logger") != std::string::npos;
    }));
    CHECK(nxrt::ipc::stub_names_requested().empty());
}

NXTEST(real_applet_proxy_exposes_focus_and_rejects_unported_controls) {
    fresh();
    nxrt::services::register_am();
    const uint32_t applet = get_service(connect("sm:"), "appletOE");
    Buf b;
    CHECK_EQ(send_msg(b, applet, cmif(0)), 0u);
    Reply opened = reply_of(b);
    REQUIRE(opened.ok && opened.msg.move.size() == 1);
    const uint32_t proxy = opened.msg.move[0];
    CHECK_EQ(send_msg(b, proxy, cmif(0)), 0u);
    Reply common = reply_of(b);
    REQUIRE(common.ok && common.msg.move.size() == 1);
#ifndef _WIN32
    CHECK_EQ(send_msg(b, proxy, cmif(2)), 0u);
    Reply window = reply_of(b);
    REQUIRE(window.ok && window.msg.move.size() == 1);
    CHECK_EQ(send_msg(b, window.msg.move[0], cmif(10)), 0u);
    CHECK_EQ(result_of(reply_of(b)), nxrt::kernel::kNotImplemented);
    nxrt::services::amctl::set_focus(true);
    CHECK_EQ(send_msg(b, window.msg.move[0], cmif(10)), 0u);
    CHECK_EQ(result_of(reply_of(b)), 0u);
    nxrt::services::amctl::set_focus(false);
    CHECK_EQ(send_msg(b, window.msg.move[0], cmif(10)), 0u);
    CHECK_EQ(result_of(reply_of(b)), nxrt::kernel::kInvalidState);
    nxrt::services::amctl::set_focus(true);
#endif
    CHECK_EQ(send_msg(b, common.msg.move[0], cmif(9)), 0u);
    CHECK_EQ(result_of(reply_of(b)), 0u);
    CHECK_EQ(at32(reply_of(b).msg.raw, 16) & 0xff, 1u); // InFocus
#ifndef _WIN32
    CHECK_EQ(send_msg(b, proxy, cmif(1)), 0u);
    Reply controller = reply_of(b);
    REQUIRE(controller.ok && controller.msg.move.size() == 1);
    CHECK_EQ(send_msg(b, controller.msg.move[0], cmif(10, pack(uint32_t{0}))), 0u);
    CHECK_EQ(result_of(reply_of(b)), nxrt::kernel::kNotImplemented);
    CHECK_EQ(send_msg(b, proxy, cmif(20)), 0u);
    Reply application = reply_of(b);
    REQUIRE(application.ok && application.msg.move.size() == 1);
    for (const uint32_t command : {320u, 321u}) {
        CHECK_EQ(send_msg(b, application.msg.move[0], cmif(command)), 0u);
        const auto reply = reply_of(b);
        CHECK_EQ(result_of(reply), 0u);
        CHECK_EQ(at32(reply.msg.raw, 16), 0u);
    }
#endif
    CHECK(nxrt::ipc::stub_names_requested().empty());
}

NXTEST(real_addon_inventory_is_empty_and_mounts_are_not_faked) {
    fresh();
    nxrt::services::register_aoc_service(nxrt::services::AddOnContentInventory::Empty);
    const uint32_t addon = get_service(connect("sm:"), "aoc:u");
    Buf b;
    CHECK_EQ(send_msg(b, addon, cmif(2)), 0u);
    CHECK_EQ(result_of(reply_of(b)), 0u);
    CHECK_EQ(at32(reply_of(b).msg.raw, 16), 0u);
    CHECK_EQ(send_msg(b, addon, cmif(8)), 0u);
    const auto reply = reply_of(b);
    REQUIRE(reply.ok && result_of(reply) == 0 && reply.msg.copy.size() == 1);
    const auto event = nxrt::kernel::handle_as<nxrt::kernel::KEvent>(reply.msg.copy[0]);
    CHECK(event && !event->signaled());
#ifndef _WIN32
    CHECK_EQ(send_msg(b, addon, cmif(50)), 0u);
    CHECK_EQ(result_of(reply_of(b)), 0u);
    GuestPage page;
    REQUIRE(page.addr != 0 && page.addr < kAddr39);
    auto* sentinel = reinterpret_cast<uint8_t*>(page.addr);
    std::fill_n(sentinel, 16, 0x5a);
    auto list = cmif(3, pack(int32_t{0}, int32_t{4}, uint64_t{0}));
    list.recv.push_back({page.addr, 16, 0});
    CHECK_EQ(send_msg(b, addon, list), 0u);
    CHECK_EQ(result_of(reply_of(b)), 0u);
    CHECK_EQ(at32(reply_of(b).msg.raw, 16), 0u);
    CHECK(std::all_of(sentinel, sentinel + 16, [](auto value) { return value == 0x5a; }));
    const auto handles = nxrt::kernel::handle_count();
    for (const uint32_t command : {6u, 7u, 11u, 12u, 200u}) {
        CHECK_EQ(send_msg(b, addon, cmif(command)), 0u);
        const auto refused = reply_of(b);
        CHECK_EQ(result_of(refused), nxrt::kernel::kNotImplemented);
        CHECK(refused.msg.move.empty() && refused.msg.copy.empty());
    }
    CHECK_EQ(send_msg(b, addon, cmif(50)), 0u);
    CHECK_EQ(result_of(reply_of(b)), 0u);
    CHECK_EQ(nxrt::kernel::handle_count(), handles);
#endif
    CHECK(nxrt::ipc::stub_names_requested().empty());
}

#ifndef _WIN32
NXTEST(addon_inventory_policy_is_explicit_and_registration_scoped) {
    fresh();
    nxrt::services::register_aoc_service();
    const auto unknown = get_service(connect("sm:"), "aoc:u");
    Buf wire;
    for (const auto command : {0u, 1u, 2u, 3u, 50u}) {
        CHECK_EQ(send_msg(wire, unknown, cmif(command)), 0u);
        const auto refused = reply_of(wire);
        CHECK_EQ(result_of(refused), nxrt::kernel::kNotImplemented);
        CHECK(refused.msg.copy.empty() && refused.msg.move.empty());
    }
    nxrt::services::register_aoc_service(nxrt::services::AddOnContentInventory::Empty);
    const auto empty = get_service(connect("sm:"), "aoc:u");
    CHECK_EQ(send_msg(wire, empty, cmif(50)), 0u);
    CHECK_EQ(result_of(reply_of(wire)), 0u);
    CHECK_EQ(send_msg(wire, unknown, cmif(50)), 0u);
    CHECK_EQ(result_of(reply_of(wire)), nxrt::kernel::kNotImplemented);
    nxrt::services::register_aoc_service();
    const auto unconfigured = get_service(connect("sm:"), "aoc:u");
    CHECK_EQ(send_msg(wire, unconfigured, cmif(50)), 0u);
    CHECK_EQ(result_of(reply_of(wire)), nxrt::kernel::kNotImplemented);
    CHECK_EQ(send_msg(wire, empty, cmif(50)), 0u);
    CHECK_EQ(result_of(reply_of(wire)), 0u);
}

NXTEST(account_client_initialization_does_not_enable_inherited_account_stubs) {
    fresh();
    nxrt::services::register_account_service();
    CHECK(!nxrt::ipc::has_service("acc:u1"));
    const uint32_t sm = connect("sm:");
    const uint32_t account = get_service(sm, "acc:u0");
    const uint32_t other = get_service(sm, "acc:u0");
    Buf wire;
    CHECK_EQ(send_msg(wire, account, cmif(150)), 0u);
    CHECK_EQ(result_of(reply_of(wire)), nxrt::kernel::kInvalidState);
    for (const uint32_t command : {100u, 140u, 160u}) {
        auto initialize = cmif(command, pack(uint64_t{0}));
        CHECK_EQ(send_msg(wire, account, initialize), 0u);
        CHECK_EQ(result_of(reply_of(wire)), nxrt::kernel::kInvalidCombination);
        initialize.has_pid = true;
        CHECK_EQ(send_msg(wire, account, initialize), 0u);
        const auto reply = reply_of(wire);
        CHECK_EQ(result_of(reply), 0u);
        CHECK(reply.msg.copy.empty() && reply.msg.move.empty());
    }
    CHECK_EQ(send_msg(wire, other, cmif(150)), 0u);
    CHECK_EQ(result_of(reply_of(wire)), nxrt::kernel::kNotImplemented);
    const size_t handles = nxrt::kernel::handle_count();
    for (const uint32_t command : {0u, 50u, 110u, 111u, 130u, 131u, 170u}) {
        CHECK_EQ(send_msg(wire, account, cmif(command, pack(uint64_t{1}, uint64_t{2}))), 0u);
        const auto reply = reply_of(wire);
        CHECK_EQ(result_of(reply), kStub);
        CHECK(reply.msg.copy.empty() && reply.msg.move.empty());
        CHECK_EQ(nxrt::kernel::handle_count(), handles);
    }
    nxrt::services::register_account_service();
    const uint32_t next = get_service(sm, "acc:u0");
    CHECK_EQ(send_msg(wire, next, cmif(150)), 0u);
    CHECK_EQ(result_of(reply_of(wire)), nxrt::kernel::kInvalidState);
    CHECK_EQ(send_msg(wire, other, cmif(150)), 0u);
    CHECK_EQ(result_of(reply_of(wire)), nxrt::kernel::kNotImplemented);
    for (const bool locked : {false, true}) {
        nxrt::services::register_account_service(locked);
        const uint32_t configured = get_service(sm, "acc:u0");
        CHECK_EQ(send_msg(wire, configured, cmif(150)), 0u);
        CHECK_EQ(result_of(reply_of(wire)), nxrt::kernel::kInvalidState);
        auto initialize = cmif(160, pack(uint64_t{0}));
        initialize.has_pid = true;
        CHECK_EQ(send_msg(wire, configured, initialize), 0u);
        CHECK_EQ(result_of(reply_of(wire)), 0u);
        CHECK_EQ(send_msg(wire, configured, cmif(150)), 0u);
        const auto reply = reply_of(wire);
        CHECK_EQ(result_of(reply), 0u);
        CHECK_EQ(at32(reply.msg.raw, 16), locked ? 1u : 0u);
        CHECK(reply.msg.copy.empty() && reply.msg.move.empty());
    }
}

NXTEST(account_local_context_and_profile_never_authenticate_a_network_account) {
    fresh();
    nxrt::services::register_account_service(false);
    const auto account = get_service(connect("sm:"), "acc:u0");
    const auto& user = nxrt::services::profile();
    const auto uid = pack(user.user_uid_hi, user.user_uid_lo);
    Buf wire;
    const auto call = [&](uint32_t handle, uint32_t command, const std::vector<uint8_t>& args = {}) {
        CHECK_EQ(send_msg(wire, handle, cmif(command, args)), 0u);
        return reply_of(wire);
    };
    for (const auto command : {5u, 101u})
        CHECK_EQ(result_of(call(account, command, uid)), nxrt::kernel::kInvalidState);
    auto initialize = cmif(160, pack(uint64_t{0}));
    initialize.has_pid = true;
    CHECK_EQ(send_msg(wire, account, initialize), 0u);
    CHECK_EQ(result_of(reply_of(wire)), 0u);
    const auto handles = nxrt::kernel::handle_count();
    for (const auto command : {5u, 101u}) {
        CHECK_EQ(result_of(call(account, command)), nxrt::kernel::kInvalidSize);
        CHECK_EQ(result_of(call(account, command, pack(uint64_t{0}, uint64_t{0}))), nxrt::services::res(124, 20));
        CHECK_EQ(result_of(call(account, command, pack(user.user_uid_hi, user.user_uid_lo ^ 1))), nxrt::services::res(124, 100));
        CHECK_EQ(nxrt::kernel::handle_count(), handles);
    }
    const auto manager = call(account, 101, uid);
    REQUIRE(result_of(manager) == 0 && manager.msg.move.size() == 1);
    CHECK_EQ(result_of(call(manager.msg.move[0], 0)), 0u);
    const auto offline_id = call(manager.msg.move[0], 1);
    REQUIRE(result_of(offline_id) == 0 && offline_id.msg.raw.size() >= 24);
    CHECK_EQ(at32(offline_id.msg.raw, 16), static_cast<uint32_t>(user.user_uid_hi ^ user.user_uid_lo));
    CHECK_EQ(at32(offline_id.msg.raw, 20), static_cast<uint32_t>((user.user_uid_hi ^ user.user_uid_lo) >> 32));
    for (const auto command : {3u, 4u})
        CHECK_EQ(result_of(call(manager.msg.move[0], command)), nxrt::services::res(124, 200));
    const auto token_context = call(manager.msg.move[0], 2);
    REQUIRE(result_of(token_context) == 0 && token_context.msg.move.size() == 1);
    const auto completed = call(token_context.msg.move[0], 0);
    REQUIRE(result_of(completed) == 0 && completed.msg.copy.size() == 1);
    const auto event = nxrt::kernel::handle_as<nxrt::kernel::KEvent>(completed.msg.copy[0]);
    CHECK(event && event->signaled());
    CHECK_EQ(result_of(call(token_context.msg.move[0], 3)), nxrt::services::res(110, 300));
    nxrt::kernel::handle_close(completed.msg.copy[0]);
    nxrt::kernel::handle_close(token_context.msg.move[0]);
    CHECK_EQ(result_of(call(manager.msg.move[0], 999)), kStub);
    const auto profile = call(account, 5, uid);
    REQUIRE(result_of(profile) == 0 && profile.msg.move.size() == 1);
    const auto base = call(profile.msg.move[0], 1);
    REQUIRE(result_of(base) == 0 && base.msg.raw.size() >= 16 + 0x38);
    CHECK(std::memcmp(base.msg.raw.data() + 16, uid.data(), uid.size()) == 0);
    CHECK(std::memcmp(base.msg.raw.data() + 16 + 0x18, user.user_nickname.data(),
                      std::min<size_t>(32, user.user_nickname.size())) == 0);
    CHECK_EQ(result_of(call(profile.msg.move[0], 0)), nxrt::kernel::kInvalidSize);
    GuestPage page;
    REQUIRE(page.addr != 0 && page.addr < kAddr39);
    auto* output = reinterpret_cast<uint8_t*>(page.addr);
    std::fill_n(output, 0x80, 0x5a);
    auto get = cmif(0);
    get.recv.push_back({1, 0x80, 0});
    CHECK_EQ(send_msg(wire, profile.msg.move[0], get), 0u);
    CHECK_EQ(result_of(reply_of(wire)), nxrt::kernel::kInvalidAddress);
    get.recv[0].addr = page.addr;
    CHECK_EQ(send_msg(wire, profile.msg.move[0], get), 0u);
    CHECK_EQ(result_of(reply_of(wire)), 0u);
    CHECK(std::all_of(output, output + 0x80, [](auto byte) { return byte == 0; }));
    for (const auto command : {10u, 11u}) {
        const auto image = call(profile.msg.move[0], command);
        CHECK_EQ(result_of(image), 0u);
        CHECK_EQ(at32(image.msg.raw, 16), 0u);
    }
    nxrt::kernel::handle_close(profile.msg.move[0]);
    nxrt::kernel::handle_close(manager.msg.move[0]);
    CHECK_EQ(nxrt::kernel::handle_count(), handles);
}

NXTEST(account_client_rejects_truncated_pid_placeholder_without_initializing) {
    fresh();
    nxrt::services::register_account_service();
    const auto account = nxrt::ipc::make_service("acc:u0");
    REQUIRE(account != nullptr);
    const uint64_t placeholder = 0;
    for (const size_t size : {size_t{0}, size_t{4}, size_t{7}}) {
        Request req;
        req.cmd = 160;
        req.has_pid = true;
        req.in = reinterpret_cast<const uint8_t*>(&placeholder);
        req.in_size = size;
        Response rsp;
        CHECK_EQ(account->handle(req, rsp), nxrt::kernel::kInvalidSize);
        CHECK(rsp.out.empty() && rsp.out_copy.empty() && rsp.out_objects.empty());
    }
    Request query;
    query.cmd = 150;
    Response rsp;
    CHECK_EQ(account->handle(query, rsp), nxrt::kernel::kInvalidState);
}
#endif

NXTEST(returned_object_is_a_session_and_copy_handle_comes_back) {
    fresh();
    const uint32_t ev = nxrt::kernel::handle_add(std::make_shared<nxrt::kernel::KEvent>());
    g_copy_handle = ev;
    const uint32_t h = get_service(connect("sm:"), "test:svc");
    REQUIRE(h != 0);
    Buf b;
    CHECK_EQ(send_msg(b, h, cmif(7)), 0u);
    Reply r = reply_of(b);
    REQUIRE(r.ok);
    CHECK_EQ(result_of(r), 0u);
    REQUIRE(r.msg.move.size() == 1);
    REQUIRE(r.msg.copy.size() == 1);
    CHECK_EQ(r.msg.copy[0], ev);
    Buf b2;
    CHECK_EQ(send_msg(b2, r.msg.move[0], cmif(1)), 0u);
    Reply r2 = reply_of(b2);
    CHECK_EQ(result_of(r2), 0u);
    CHECK_EQ(at32(r2.msg.raw, 16), 0xCAFEu);
}

NXTEST(error_result_is_delivered_and_output_dropped) {
    fresh();
    const uint32_t h = get_service(connect("sm:"), "test:svc");
    REQUIRE(h != 0);
    Buf b;
    CHECK_EQ(send_msg(b, h, cmif(8)), 0u);
    Reply r = reply_of(b);
    REQUIRE(r.ok);
    CHECK_EQ(result_of(r), 0x2A02u);
    CHECK_MSG(at32(r.msg.raw, 16) == 0 || r.msg.raw.size() < 20, "output of a failed command reached the reply");
    CHECK(r.msg.move.empty());
}

NXTEST(unknown_command_of_real_service_is_stub_result) {
    fresh();
    const uint32_t h = get_service(connect("sm:"), "test:svc");
    REQUIRE(h != 0);
    Buf b;
    CHECK_EQ(send_msg(b, h, cmif(99)), 0u);
    CHECK_EQ(result_of(reply_of(b)), kStub);
    bool found = false;
    for (const auto& st : nxrt::ipc::service_stats())
        if (st.name == "test:svc") found = st.unhandled.count(99) && st.unhandled.at(99) == 1;
    CHECK_MSG(found, "unhandled command 99 not counted for test:svc");
}

NXTEST(convert_to_domain_then_domain_invoke) {
    fresh();
    const uint32_t h = get_service(connect("sm:"), "test:svc");
    REQUIRE(h != 0);
    CHECK_EQ(convert(h), 1u);
    Buf b;
    CHECK_EQ(send_msg(b, h, domain_msg(1, 1, 5, pack(uint32_t{40}, uint32_t{2}))), 0u);
    Reply r = reply_of(b);
    REQUIRE(r.ok);
    CHECK_EQ(at32(r.msg.raw, 0), 0u);           // OutObjectCount
    CHECK_EQ(result_of(r, 16), 0u);
    CHECK_EQ(at32(r.msg.raw, 32), 42u);         // payload after the SFCO header
}

NXTEST(domain_returns_object_ids_and_close_removes_them) {
    fresh();
    const uint32_t h = get_service(connect("sm:"), "test:svc");
    REQUIRE(h != 0);
    REQUIRE(convert(h) == 1);
    Buf b;
    CHECK_EQ(send_msg(b, h, domain_msg(1, 1, 7, {})), 0u);
    Reply r = reply_of(b);
    REQUIRE(r.ok);
    CHECK_EQ(result_of(r, 16), 0u);
    CHECK_EQ(at32(r.msg.raw, 0), 1u);           // one out object
    CHECK_EQ(at32(r.msg.raw, 32), 2u);          // its id, after the (empty) payload
    CHECK(r.msg.move.empty());

    Buf b2;
    CHECK_EQ(send_msg(b2, h, domain_msg(2, 1, 1, {})), 0u);
    Reply r2 = reply_of(b2);
    CHECK_EQ(result_of(r2, 16), 0u);
    CHECK_EQ(at32(r2.msg.raw, 32), 0xCAFEu);

    Buf b3;
    CHECK_EQ(send_msg(b3, h, domain_msg(2, 2, 0, {})), 0u);   // close object 2
    Reply r3 = reply_of(b3);
    REQUIRE(r3.ok);
    CHECK_EQ(at32(r3.msg.raw, 0), 0u);
    CHECK_EQ(result_of(r3, 16), 0u);

    Buf b4;
    CHECK_EQ(send_msg(b4, h, domain_msg(2, 1, 1, {})), 0u);
    CHECK_EQ(result_of(reply_of(b4), 16), 0xF601u);
}

NXTEST(clone_current_object_gives_second_working_session) {
    fresh();
    const uint32_t h = get_service(connect("sm:"), "test:svc");
    REQUIRE(h != 0);
    Buf b;
    Message m;
    m.type = nxrt::hipc::kInvoke2ManagerMethod;
    m.raw = raw_sfci(2);
    CHECK_EQ(send_msg(b, h, m), 0u);
    Reply r = reply_of(b);
    REQUIRE(r.ok);
    CHECK_EQ(result_of(r), 0u);
    REQUIRE(r.msg.move.size() == 1);
    Buf b2;
    CHECK_EQ(send_msg(b2, r.msg.move[0], cmif(5, pack(uint32_t{40}, uint32_t{2}))), 0u);
    CHECK_EQ(at32(reply_of(b2).msg.raw, 16), 42u);
}

NXTEST(query_pointer_buffer_size_answers_0x8000) {
    fresh();
    Buf b;
    Message m;
    m.type = nxrt::hipc::kInvoke2ManagerMethod;
    m.raw = raw_sfci(3);
    CHECK_EQ(send_msg(b, connect("sm:"), m), 0u);
    Reply r = reply_of(b);
    CHECK_EQ(result_of(r), 0u);
    CHECK_EQ(at32(r.msg.raw, 16) & 0xFFFFu, 0x8000u);
}

NXTEST(copy_from_current_domain_gives_session_to_object) {
    fresh();
    const uint32_t h = get_service(connect("sm:"), "test:svc");
    REQUIRE(h != 0);
    REQUIRE(convert(h) == 1);
    Buf b;
    Message m;
    m.type = nxrt::hipc::kInvoke2ManagerMethod;
    m.raw = raw_sfci(1, pack(uint32_t{1}));
    CHECK_EQ(send_msg(b, h, m), 0u);
    Reply r = reply_of(b);
    CHECK_EQ(result_of(r), 0u);
    REQUIRE(r.msg.move.size() == 1);
    Buf b2;
    CHECK_EQ(send_msg(b2, r.msg.move[0], cmif(5, pack(uint32_t{1}, uint32_t{1}))), 0u);
    CHECK_EQ(at32(reply_of(b2).msg.raw, 16), 2u);
}

NXTEST(tipc_get_service_handle_and_tipc_invoke) {
    fresh();
    const uint32_t sm = connect("sm:");
    // TIPC: type 17 = command 1; the raw data is the 8-byte name, no SFCI header, no padding.
    Message m;
    m.type = nxrt::hipc::kTipcBase + 1;
    m.raw = {'t', 'e', 's', 't', ':', 's', 'v', 'c'};
    Buf b;
    CHECK_EQ(send_msg(b, sm, m), 0u);
    // The reply: header0 type 0, special header with one move handle, then the result word directly (TIPC is unpadded).
    CHECK_EQ(b.p[0] & 0xFFFFu, 0u);
    CHECK_EQ(b.p[1] >> 31, 1u);
    CHECK_EQ((b.p[2] >> 5) & 0xF, 1u);
    const uint32_t h = b.p[3];
    CHECK(h != 0);
    CHECK_EQ(b.p[4], 0u);

    // TIPC command 5 (type 21) on that session: raw = two u32; the reply carries the result, then the sum, unpadded.
    Message m2;
    m2.type = nxrt::hipc::kTipcBase + 5;
    m2.raw = pack(uint32_t{3}, uint32_t{4});
    Buf b2;
    CHECK_EQ(send_msg(b2, h, m2), 0u);
    CHECK_EQ(b2.p[2], 0u);
    CHECK_EQ(b2.p[3], 7u);
}

NXTEST(release_keeps_the_handle_until_closed) {
    fresh();
    const uint32_t h = get_service(connect("sm:"), "test:svc");
    REQUIRE(h != 0);
    Buf b;
    Message m;
    m.type = nxrt::hipc::kRelease;
    CHECK_EQ(send_msg(b, h, m), 0u);
    // The client closes the handle itself afterwards (svcCloseHandle): it must still be there.
    CHECK(nxrt::kernel::handle_as<nxrt::ipc::KSession>(h) != nullptr);
    nxrt::kernel::handle_close(h);
    Buf b2;
    CHECK_EQ(send_msg(b2, h, cmif(5, pack(uint32_t{1}, uint32_t{2}))), nxrt::kernel::kInvalidHandle);
}

NXTEST(invalid_session_handle_returns_e401) {
    fresh();
    Buf b;
    CHECK_EQ(nxrt::ipc::send_sync_request(nullptr, 0x7FFFFFF0u, b.addr(), 0x100), nxrt::kernel::kInvalidHandle);
}

NXTEST(malformed_messages_return_e801_without_crashing) {
    fresh();
    const uint32_t sm = connect("sm:");
    Buf b;
    // shorter than the two header words
    b.p[0] = 4;
    CHECK_EQ(nxrt::ipc::send_sync_request(nullptr, sm, b.addr(), 4), 0xE801u);
    // header claims more raw words than the message size holds
    CHECK(build_into(b, cmif(0)));
    CHECK_EQ(nxrt::ipc::send_sync_request(nullptr, sm, b.addr(), 0x10), 0xE801u);
    // an all-ones buffer: special header, counts and raw size out of range
    std::memset(b.p, 0xFF, 0x100);
    CHECK_EQ(nxrt::ipc::send_sync_request(nullptr, sm, b.addr(), 0x100), 0xE801u);
    // a message type that is not a request (type 9)
    Message u;
    u.type = 9;
    u.raw = raw_sfci(0);
    CHECK_EQ(send_msg(b, sm, u), 0xE801u);
}

NXTEST(bad_sfci_magic_answers_f601_in_the_header) {
    fresh();
    const uint32_t sm = connect("sm:");
    Message m = cmif(0);
    m.raw[0] ^= 0xFF;
    Buf b;
    CHECK_EQ(send_msg(b, sm, m), 0u);
    CHECK_EQ(result_of(reply_of(b)), 0xF601u);
}

NXTEST(domain_unknown_object_answers_f601) {
    fresh();
    const uint32_t h = get_service(connect("sm:"), "test:svc");
    REQUIRE(h != 0);
    REQUIRE(convert(h) == 1);
    Buf b;
    CHECK_EQ(send_msg(b, h, domain_msg(99, 1, 1, {})), 0u);
    CHECK_EQ(result_of(reply_of(b), 16), 0xF601u);
}

NXTEST(svc_connect_and_send_sync_request) {
    fresh();
    nxrt::svc_init();
    ::Ctx c{};
    c.x[1] = reinterpret_cast<uint64_t>("sm:");
    nxrt::svc_dispatch(&c, 0x1F);   // ConnectToNamedPort
    CHECK_EQ(c.x[0], 0u);
    const uint32_t sm = static_cast<uint32_t>(c.x[1]);
    CHECK(sm != 0);

    // SendSyncRequest: the request is in the TLS buffer at TPIDRRO_EL0
    Message m = cmif(0);
    m.has_pid = true;
    m.pid = 7;
    Buf tls;
    CHECK(build_into(tls, m));
    c.x[0] = sm;
    c.tpidrro = tls.addr();
    nxrt::svc_dispatch(&c, 0x21);
    CHECK_EQ(c.x[0], 0u);
    CHECK_EQ(result_of(reply_of(tls)), 0u);

    // SendSyncRequestWithUserBuffer: GetServiceHandle("test:svc") in a user buffer
    Buf ub;
    char name[8] = {'t', 'e', 's', 't', ':', 's', 'v', 'c'};
    CHECK(build_into(ub, cmif(1, std::vector<uint8_t>(name, name + 8))));
    c.x[0] = ub.addr();
    c.x[1] = 0x100;
    c.x[2] = sm;
    nxrt::svc_dispatch(&c, 0x22);
    CHECK_EQ(c.x[0], 0u);
    Reply r = reply_of(ub);
    REQUIRE(r.ok);
    CHECK_EQ(r.msg.move.size(), 1u);
}

NXTEST(connect_name_rules_truncate_and_reject_empty) {
    fresh();
    nxrt::ipc::register_service("abcdefghijkl", [] { return make_obj_service(); });
    nxrt::svc_init();
    ::Ctx c{};
    c.x[1] = reinterpret_cast<uint64_t>("abcdefghijklmnop");
    nxrt::svc_dispatch(&c, 0x1F);
    CHECK_EQ(c.x[0], 0u);
    CHECK(c.x[1] != 0);
    const auto session = nxrt::kernel::handle_as<nxrt::ipc::KSession>(static_cast<uint32_t>(c.x[1]));
    REQUIRE(session != nullptr);
    CHECK_EQ(session->svc->name(), std::string("test:obj"));
    c.x[1] = reinterpret_cast<uint64_t>("");
    nxrt::svc_dispatch(&c, 0x1F);
    CHECK_EQ(c.x[0], 0xCC01u);
    c.x[1] = 0;
    nxrt::svc_dispatch(&c, 0x1F);
    CHECK_EQ(c.x[0], 0xCC01u);
}

NXTEST(handler_exception_becomes_invalid_state) {
    fresh();
    const uint32_t h = get_service(connect("sm:"), "test:svc");
    REQUIRE(h != 0);
    Buf b;
    CHECK_EQ(send_msg(b, h, cmif(11)), 0u);
    CHECK_EQ(result_of(reply_of(b)), nxrt::kernel::kInvalidState);
}

NXTEST(hipc_vectors_route_to_stubs) {
    fresh();
    int routed = 0;
    for (size_t i = 0; i < nxrt_test::kHipcVectorCount; ++i) {
        const HipcVec& v = nxrt_test::kHipcVectors[i];
        const std::string name = v.name;
        const uint32_t h = nxrt::ipc::create_session_handle(std::make_shared<StubService>("vec:test"));
        const bool domain = name == "domain_request" || name == "domain_close";
        if (domain) {
            REQUIRE(convert(h) == 1);
            auto dom = domain_of(h);
            REQUIRE(dom != nullptr);
            dom->objects[5] = std::make_shared<StubService>("vec:obj5");
        }
        Buf b;
        std::memcpy(b.p, v.words, v.n_words * 4u);
        const uint32_t rc = nxrt::ipc::send_sync_request(nullptr, h, b.addr(), 0x100);
        if (v.type == 0) {   // a response sent as a request
            CHECK_MSG(rc == 0xE801u, name + ": response vector not rejected");
        } else if (v.type == nxrt::hipc::kRelease) {
            CHECK_MSG(rc == 0 && nxrt::kernel::handle_as<nxrt::ipc::KSession>(h) != nullptr, name + ": handle must stay open until svcCloseHandle");
        } else {
            CHECK_MSG(rc == 0, name + ": svc result " + std::to_string(rc));
            if (v.type == nxrt::hipc::kTipcBase + 1) {
                CHECK_MSG(b.p[2] == kStub, name + ": TIPC result is not the stub result");
            } else if (name == "control_convert_domain" || name == "control_query_pointer_buffer") {
                Reply r = reply_of(b);
                CHECK_MSG(r.ok, name + ": reply does not parse");
            } else if (name == "domain_close") {
                Reply r = reply_of(b);
                CHECK_MSG(r.ok && result_of(r, 16) == 0 && at32(r.msg.raw, 0) == 0, name + ": empty domain reply expected");
            } else {
                Reply r = reply_of(b);
                CHECK_MSG(r.ok, name + ": reply does not parse");
                const uint32_t want = domain ? 16 : 0;
                CHECK_MSG(result_of(r, want) == kStub, name + ": stub result expected");
            }
        }
        ++routed;
    }
    CHECK_EQ(routed, static_cast<int>(nxrt_test::kHipcVectorCount));
}

NXTEST(service_stats_and_summary_count_requests) {
    fresh();
    const uint32_t h = get_service(connect("sm:"), "test:svc");
    REQUIRE(h != 0);
    Buf b;
    for (int i = 0; i < 3; ++i) CHECK_EQ(send_msg(b, h, cmif(5)), 0u);
    CHECK_EQ(send_msg(b, h, cmif(99)), 0u);
    bool found = false;
    for (const auto& st : nxrt::ipc::service_stats())
        if (st.name == "test:svc") found = st.requests == 4 && !st.stub;
    CHECK_MSG(found, "test:svc requests not counted as 4");
    const std::string s = nxrt::ipc::ipc_summary();
    CHECK_MSG(s.find("test:svc: 4 requests, 1 unhandled") != std::string::npos, "summary: " + s);
}

NXTEST(unavailable_name_is_recorded_once) {
    fresh();
#ifdef _WIN32
    connect("foo:bar");
    connect("foo:bar");
#else
    const auto handles = nxrt::kernel::handle_count();
    uint32_t handle = 0xDEAD;
    CHECK_EQ(nxrt::ipc::connect_named_port("foo:bar", &handle), nxrt::kernel::kNotFound);
    CHECK_EQ(nxrt::ipc::connect_named_port("foo:bar", &handle), nxrt::kernel::kNotFound);
    CHECK_EQ(handle, 0xDEADu);
    CHECK_EQ(nxrt::kernel::handle_count(), handles);
#endif
    int n = 0;
    for (const std::string& s : nxrt::ipc::stub_names_requested()) n += s == "foo:bar";
    CHECK_EQ(n, 1);
}

NXTEST(registry_reset_keeps_sm) {
    fresh();
    CHECK(nxrt::ipc::has_service("test:svc"));
    nxrt::ipc::registry_reset();
    CHECK(!nxrt::ipc::has_service("test:svc"));
    CHECK(nxrt::ipc::has_service("sm:"));
    CHECK(nxrt::ipc::make_service("sm:") != nullptr);
    CHECK(!nxrt::ipc::make_service("sm:")->is_stub());
    CHECK_EQ(connect("sm:") != 0, true);
}

NXTEST(oversized_reply_answers_f601) {
    fresh();
    const uint32_t h = get_service(connect("sm:"), "test:big");
    REQUIRE(h != 0);
    Buf b;
    CHECK_EQ(send_msg(b, h, cmif(1)), 0u);
    CHECK_EQ(result_of(reply_of(b)), 0xF601u);
}

NXTEST(moved_handles_reach_the_service_and_are_consumed) {
    fresh();
    const uint32_t h = get_service(connect("sm:"), "test:svc");
    REQUIRE(h != 0);
    Buf b;
    CHECK_EQ(send_msg(b, h, cmif(7)), 0u);
    Reply r = reply_of(b);
    REQUIRE(r.msg.move.size() == 1);
    const uint32_t obj = r.msg.move[0];

    Message m = cmif(10);
    m.move.push_back(obj);
    Buf b2;
    CHECK_EQ(send_msg(b2, h, m), 0u);
    Reply r2 = reply_of(b2);
    CHECK_EQ(result_of(r2), 0u);
    CHECK_EQ(at32(r2.msg.raw, 16), 1u);
    CHECK_EQ(at32(r2.msg.raw, 20), 1u);
    // a move transfers the handle: the client no longer has it
    Buf b3;
    CHECK_EQ(send_msg(b3, obj, cmif(1)), nxrt::kernel::kInvalidHandle);

    // a moved handle that is not a session arrives as an empty interface
    const uint32_t ev = nxrt::kernel::handle_add(std::make_shared<nxrt::kernel::KEvent>());
    Message m2 = cmif(10);
    m2.move.push_back(ev);
    Buf b4;
    CHECK_EQ(send_msg(b4, h, m2), 0u);
    CHECK_EQ(at32(reply_of(b4).msg.raw, 16), 1u);
    CHECK_EQ(at32(reply_of(b4).msg.raw, 20), 0u);
}

NXTEST(sm_empty_name_is_invalid_service_name) {
    fresh();
    Buf b;
    CHECK_EQ(send_msg(b, connect("sm:"), cmif(1, std::vector<uint8_t>(8, 0))), 0u);
    CHECK_EQ(result_of(reply_of(b)), nxrt::kernel::make_result(21, 6));
}

NXTEST(stress_four_threads_four_sessions) {
    fresh();
    const uint32_t sm = connect("sm:");
    uint32_t h[4];
    for (uint32_t& x : h) {
        x = get_service(sm, "test:svc");
        REQUIRE(x != 0);
    }
    std::atomic<int> bad{0};
    std::vector<std::thread> threads;
    for (uint32_t t = 0; t < 4; ++t) {
        threads.emplace_back([&bad, &h, t] {
            Buf b;
            for (uint32_t i = 0; i < 2000; ++i) {
                Message m = cmif(5, pack(i, t));
                std::string err;
                if (nxrt::hipc::build(m, b.p, kMsgWords, &err) == 0) {
                    bad++;
                    continue;
                }
                if (nxrt::ipc::send_sync_request(nullptr, h[t], b.addr(), 0x100) != 0) {
                    bad++;
                    continue;
                }
                Reply r;
                if (!nxrt::hipc::parse(b.p, kMsgWords, r.msg, &err) || result_of(r) != 0 || at32(r.msg.raw, 16) != i + t) bad++;
            }
        });
    }
    for (auto& th : threads) th.join();
    CHECK_EQ(bad.load(), 0);
}
