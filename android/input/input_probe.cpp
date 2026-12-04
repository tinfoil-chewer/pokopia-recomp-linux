// SPDX-License-Identifier: GPL-3.0-or-later
#include "android_input.h"
#include "hid_shm.h"
#include "services_internal.h"
#include "nxrt/config.h"
#include "nxrt/hipc.h"
#include "nxrt/jc2_mouse.h"
#include "nxrt/log.h"
#include "nxrt/memory.h"
#include <array>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <limits>

namespace {
void require(bool ok, const char* message) {
    if (!ok) {
        std::fprintf(stderr, "FAIL: %s\n", message);
        std::exit(1);
    }
}
template<class T> T read(const uint8_t* p, size_t offset = 0) {
    T value;
    std::memcpy(&value, p + offset, sizeof value);
    return value;
}

// Real HIPC/CMIF dispatch, handles and shared memory; no test-only HID service.
nxrt::hipc::Message dispatch(uint32_t handle, const nxrt::hipc::Message& request,
                            uint32_t expected_result = 0) {
    nxrt::hipc::Message reply;
    alignas(16) std::array<uint32_t, 64> words{};
    std::string error;
    require(nxrt::hipc::build(request, words.data(), words.size(), &error) != 0, "build HIPC request");
    require(nxrt::ipc::send_sync_request(nullptr, handle, reinterpret_cast<uintptr_t>(words.data()),
                                      sizeof words) == 0, "production SendSyncRequest");
    require(nxrt::hipc::parse(words.data(), words.size(), reply, &error), "parse HIPC response");
    require(reply.raw.size() >= 16 && read<uint32_t>(reply.raw.data()) == 0x4f434653, "CMIF response header");
    require(read<uint32_t>(reply.raw.data(), 8) == expected_result, "CMIF expected Result");
    if (expected_result)
        // A no-handle CMIF reply has eight trailing HIPC alignment bytes.
        require(reply.copy.empty() && reply.move.empty() && reply.raw.size() == 24
                && read<uint64_t>(reply.raw.data(), 16) == 0,
                "failed command returns no handles or fake readings");
    return reply;
}

nxrt::hipc::Message call(uint32_t handle, uint32_t cmd, uint32_t argument = 1,
                        uint32_t expected_result = 0, const std::vector<uint32_t>& ids = {},
                        uint64_t trailing_argument = 0) {
    nxrt::hipc::Message request;
    request.type = 4;
    request.has_pid = true;
    request.raw.resize(32);
    const uint32_t header[] = {0x49434653, 0, cmd, 0, argument, 0, 0, 0};
    std::memcpy(request.raw.data(), header, sizeof header);
    std::memcpy(request.raw.data() + 24, &trailing_argument, sizeof trailing_argument);
    if (!ids.empty()) {
        const size_t size = ids.size() * sizeof(uint32_t);
        const auto address = nxrt::mem::alloc_kernel(size);
        require(address != 0, "allocate guest npad ID descriptor buffer");
        std::memcpy(reinterpret_cast<void*>(address), ids.data(), size);
        request.send.push_back({address, size, 0});
    }
    return dispatch(handle, request, expected_result);
}

using Vibration = std::array<float, 4>;
void send_vibration(uint32_t server, uint32_t handle, const Vibration& value) {
    nxrt::hipc::Message request;
    request.type = 4;
    request.has_pid = true;
    request.raw.resize(48);
    const uint32_t header[] = {0x49434653, 0, 201, 0, handle};
    std::memcpy(request.raw.data(), header, sizeof header);
    std::memcpy(request.raw.data() + 20, value.data(), sizeof value);
    auto reply = dispatch(server, request);
    require(reply.copy.empty() && reply.move.empty(), "retaining vibration acquires no hardware");
}

void require_vibration(uint32_t server, uint32_t handle, const Vibration& value) {
    const auto reply = call(server, 202, handle);
    require(reply.raw.size() >= 32 && reply.copy.empty() && reply.move.empty()
            && std::memcmp(reply.raw.data() + 16, value.data(), sizeof value) == 0,
            "vibration readback retains four floats per handle");
}

// Byte offsets independently checked against public libnx hid.h:
// HidSharedMemory.npad, HidNpadInternalState and HidNpadCommonStateAtomicStorage.
const uint8_t* latest(const uint8_t* entry, size_t lifo = 0x28, size_t stride = 0x30,
                      size_t sample_offset = 8) {
    const uint8_t* ring = entry + lifo;
    require(read<uint64_t>(ring, 8) == 17, "17-entry libnx LIFO capacity");
    const uint64_t index = read<uint64_t>(ring, 0x10);
    require(index < 17 && read<uint64_t>(ring, 0x18) <= 16, "bounded LIFO header");
    const uint8_t* storage = ring + 0x20 + index * stride;
    const uint64_t sequence = read<uint64_t>(storage);
    require(!(sequence & 1) && sequence == 2 * read<uint64_t>(storage, sample_offset),
            "stable even sequence and state sample");
    return storage;
}
}  // namespace

int main() {
    namespace hid = nxrt::hid;
    namespace services = nxrt::services;
    nxrt::LogOptions logging;
    logging.path = "";
    nxrt::log_init(logging);
    nxrt::config_set("am", "operation_mode", "docked");
    hid::jc2_mouse_set_mode(hid::Jc2MouseMode::Off);
    require(nxrt::mem::init(), "initialize production memory");
    services::register_hid();
    services::hid_set_background_sampling(false);
    nxrt::android::install_input_source();
    auto source = nxrt::android::input_source();
    source->clear();
    require(hid::input_source() == source, "service reads the Android source");
    require(!source->connect(-1) && source->connect(42), "valid device registration");
    require(!source->key(43, 96, true) && !source->motion(43, {}), "unregistered stale events rejected");
    require(!source->key(42, 4, true) && !source->key(42, 110, true), "system back/home are not stolen");

    uint32_t server = 0;
    require(nxrt::ipc::connect_named_port("hid", &server) == 0 && server, "connect production hid");
    // Former success/no-op, fake capability and zero-handle paths must fail on
    // the real wire before touching service state or creating child objects.
    for (uint32_t command : {1u, 11u, 21u, 31u, 60u, 62u, 69u, 82u, 91u,
                             107u, 122u, 134u, 207u, 208u, 209u, 210u, 212u, 300u,
                             400u, 1000u, 1002u, 3110u, 3113u, 3130u, 3134u, 3135u,
                             3139u, 3140u, 3141u, 3142u, 3143u})
        call(server, command, 0, nxrt::kernel::kNotImplemented);
    unsigned sink_calls = 0;
    hid::set_vibration_sink([](uint32_t, int, const hid::VibrationValue&, void* user) {
        ++*static_cast<unsigned*>(user);
    }, &sink_calls);
    constexpr uint32_t left = 3, right = 0x10003;
    for (const auto [handle, type, position] :
         {std::array<uint32_t, 3>{left, 1, 1}, {right, 1, 2}, {8, 2, 0}, {0, 0, 0}}) {
        const auto info = call(server, 200, handle);
        require(info.raw.size() >= 24 && read<uint32_t>(info.raw.data(), 16) == type
                && read<uint32_t>(info.raw.data(), 20) == position
                && info.copy.empty() && info.move.empty(), "upstream logical vibration type and position");
    }
    call(server, 200, 0x903, services::res(202, 123));
    call(server, 200, 0x20003, services::res(202, 124));
    auto vibration_list = call(server, 203);
    require(vibration_list.move.size() == 1 && vibration_list.copy.empty(),
            "active vibration list returns a real service session");
    call(vibration_list.move[0], 0, left);
    call(vibration_list.move[0], 1, left, nxrt::kernel::kStubService);
    require_vibration(server, left, {});
    const Vibration single{0.25f, 160.0f, 0.5f, 320.0f};
    send_vibration(server, left, single);
    require_vibration(server, left, single);
    require_vibration(server, right, {});
    for (uint32_t permitted : {0u, 1u}) {
        call(server, 204, permitted);
        send_vibration(server, left, single);
        require_vibration(server, left, single);
        const auto permission = call(server, 205);
        require(read<uint8_t>(permission.raw.data(), 16) == permitted,
                "vibration permission retained and read back");
    }
    const std::array<uint32_t, 2> batch_handles{left, right};
    const std::array<Vibration, 2> batch_values{{{0.75f, 120.0f, 0.125f, 240.0f},
                                              {0.5f, 80.0f, 1.0f, 400.0f}}};
    nxrt::hipc::Message batch;
    batch.type = 4;
    batch.has_pid = true;
    batch.raw.resize(32);
    uint32_t batch_header[] = {0x49434653, 0, 206, 0};
    std::memcpy(batch.raw.data(), batch_header, sizeof batch_header);
    const auto handles_address = nxrt::mem::alloc_kernel(sizeof batch_handles);
    const auto values_address = nxrt::mem::alloc_kernel(sizeof batch_values);
    require(handles_address && values_address, "allocate owned vibration descriptor buffers");
    std::memcpy(reinterpret_cast<void*>(handles_address), batch_handles.data(), sizeof batch_handles);
    std::memcpy(reinterpret_cast<void*>(values_address), batch_values.data(), sizeof batch_values);
    batch.send = {{handles_address, sizeof batch_handles, 0}, {values_address, sizeof batch_values, 0}};
    dispatch(server, batch);
    require_vibration(server, left, batch_values[0]);
    require_vibration(server, right, batch_values[1]);
    std::memcpy(reinterpret_cast<void*>(values_address), single.data(), sizeof single);
    batch.send[1].size = sizeof single;
    dispatch(server, batch);
    require_vibration(server, left, single);
    require_vibration(server, right, batch_values[1]);
    std::array<uint32_t, 17> capped_handles{};
    std::array<Vibration, 17> capped_values{};
    for (size_t i = 0; i < capped_handles.size(); ++i) {
        capped_handles[i] = 0x100000 + static_cast<uint32_t>(i);
        capped_values[i] = single;
    }
    const auto capped_handles_address = nxrt::mem::alloc_kernel(sizeof capped_handles);
    const auto capped_values_address = nxrt::mem::alloc_kernel(sizeof capped_values);
    require(capped_handles_address && capped_values_address, "allocate owned Switch2 vibration cap buffers");
    std::memcpy(reinterpret_cast<void*>(capped_handles_address), capped_handles.data(), sizeof capped_handles);
    std::memcpy(reinterpret_cast<void*>(capped_values_address), capped_values.data(), sizeof capped_values);
    const uint16_t switch2_form = 2;
    batch_header[2] = 214;
    std::memcpy(batch.raw.data(), batch_header, sizeof batch_header);
    std::memcpy(batch.raw.data() + 24, &switch2_form, sizeof switch2_form);
    auto capped_batch = batch;
    capped_batch.send = {{capped_handles_address, sizeof capped_handles, 0},
                        {capped_values_address, sizeof capped_values, 0}};
    dispatch(server, capped_batch);
    require_vibration(server, capped_handles[15], single);
    require_vibration(server, capped_handles[16], {});
    std::memcpy(reinterpret_cast<void*>(values_address), batch_values.data(), sizeof batch_values);
    batch.send[1].size = sizeof batch_values;
    dispatch(server, batch);
    require_vibration(server, left, batch_values[0]);
    require_vibration(server, right, batch_values[1]);
    batch.send[1].size = sizeof(Vibration);
    std::memcpy(reinterpret_cast<void*>(values_address), single.data(), sizeof single);
    dispatch(server, batch);
    require_vibration(server, left, single);
    require_vibration(server, right, batch_values[1]);
    require(sink_calls == 0, "Android vibration retains values without invoking an installed sink");
    call(server, 3112, 0);
    call(server, 3136, 1, 0, {}, 0x03040201);
    call(server, 3137, 1, 0, {}, 0x05040201);
    call(server, 3138, 6);
    nxrt::hipc::Message range;
    range.type = 4;
    range.raw.resize(32);
    const uint32_t range_header[] = {0x49434653, 0, 3132, 0, 1280, 720, 0, 0};
    std::memcpy(range.raw.data(), range_header, sizeof range_header);
    dispatch(server, range);
    auto pointer_range = call(server, 3133);
    require(read<int32_t>(pointer_range.raw.data(), 16) == 1280
            && read<int32_t>(pointer_range.raw.data(), 20) == 720,
            "retained pointer range roundtrips without acquiring a pointer");
    std::memset(range.raw.data() + 16, 0, 8);
    dispatch(server, range);
    pointer_range = call(server, 3133);
    require(read<int32_t>(pointer_range.raw.data(), 16) == 1280
            && read<int32_t>(pointer_range.raw.data(), 20) == 720, "upstream nonpositive range preserves configuration");
    call(server, 3111);
    call(server, 3131);
    auto create = call(server, 0);
    require(create.move.size() == 1, "CreateAppletResource session handle");
    const uint32_t resource = create.move[0];
    auto get_memory = call(resource, 0);
    require(get_memory.copy.size() == 1, "GetSharedMemoryHandle copy handle");
    auto memory = nxrt::kernel::handle_as<nxrt::kernel::KSharedMemory>(get_memory.copy[0]);
    require(memory && memory->size == 0x40000, "Horizon HID shared memory size");
    const auto guest = nxrt::mem::layout().alias_base;
    require(nxrt::mem::shared_map(memory->host, memory->size, guest, nxrt::mem::Prot::R),
            "guest read-only shared-memory alias");
    const auto* base = reinterpret_cast<const uint8_t*>(guest);
    const auto* p1 = base + 0x9a00;
    call(server, 103);  // ActivateNpad
    call(server, 100);  // SetSupportedNpadStyleSet: FullKey
    auto styles = call(server, 101);
    require(styles.raw.size() >= 20 && read<uint32_t>(styles.raw.data(), 16) == 1, "read requested style filter");
    for (uint64_t mode : {0ull, 1ull, 2ull}) {
        call(server, 128, 1, 0, {}, mode);
        auto declaration = call(server, 129);
        require(declaration.raw.size() >= 24 && read<uint64_t>(declaration.raw.data(), 16) == mode
                && declaration.copy.empty() && declaration.move.empty(),
                "handheld activation declaration roundtrips without acquiring a device");
    }
    call(server, 102, 0, 0, {0, 1, 2, 3, 4, 5, 6, 7});
    auto style_event = call(server, 106, 0);
    require(style_event.copy.size() == 1 &&
            nxrt::kernel::handle_as<nxrt::kernel::KEvent>(style_event.copy[0]) != nullptr,
            "supported npad style update returns a real kernel event");
    nxrt::kernel::handle_close(style_event.copy[0]);
    services::hid_sample_once();
    require(read<uint32_t>(p1) == 0 && read<uint64_t>(latest(p1), 0x10) == 0,
            "inactive Activity has no phantom connected controller");
    require(read<uint8_t>(call(server, 211, left).raw.data(), 16) == 0,
            "mounted metadata does not invent a pad while inactive");
    source->lifecycle(true, true);
    call(server, 102, 0, 0, {7});
    services::hid_sample_once();
    require(read<uint32_t>(p1) == 0, "guest ID filter excludes player one");
    call(server, 102, 0, 0, {0, 1, 2, 3, 4, 5, 6, 7});
    services::hid_sample_once();
    require(read<uint32_t>(p1) == 1, "guest ID filter re-enables connected FullKey");
    require(read<uint8_t>(call(server, 211, left).raw.data(), 16) == 1
            && read<uint8_t>(call(server, 211, 0x903).raw.data(), 16) == 0,
            "mounted metadata follows sampled connected pad and invalid IDs stay unmounted");
    nxrt::config_set("am", "operation_mode", "handheld");
    services::profile_reload();
    require(!services::profile().docked, "handheld sampling profile is active for the no-phantom assertion");
    call(server, 100, 3);  // Permit FullKey and Handheld so filters cannot hide a phantom pad.
    call(server, 102, 0, 0, {0, 1, 2, 3, 4, 5, 6, 7, 0x20});
    services::hid_sample_once();
    require(read<uint32_t>(p1) == 1 && read<uint32_t>(p1 + 8 * 0x5000) == 0,
            "handheld declaration/mode cannot duplicate external FullKey as handheld");
    nxrt::config_set("am", "operation_mode", "docked");
    services::profile_reload();
    call(server, 100, 1);
    call(server, 102, 0, 0, {0, 1, 2, 3, 4, 5, 6, 7});
    call(server, 104);
    const uint64_t before_inactive = read<uint64_t>(latest(p1), 8);
    services::hid_sample_once();
    require(read<uint64_t>(latest(p1), 8) == before_inactive, "deactivated npad stops sampling");
    call(server, 109);
    services::hid_sample_once();
    require(read<uint64_t>(latest(p1), 8) == before_inactive + 1, "revision activation resumes sampling");

    struct KeyCase { int code; unsigned bit; };
    const KeyCase keys[] = {{96,1},{97,0},{99,3},{100,2},{102,6},{103,7},{104,8},{105,9},
                           {106,4},{107,5},{108,10},{109,11},{19,13},{20,15},{21,12},{22,14}};
    for (const auto& test : keys) {
        require(source->key(42, test.code, true), "mapped Android key down");
        source->key(42, test.code, true);  // repeat must not toggle or latch
        services::hid_sample_once();
        require(read<uint32_t>(p1) == 1 && read<uint32_t>(p1, 4) == 0, "FullKey style and dual assignment");
        require(read<uint64_t>(latest(p1), 0x10) == (1ull << test.bit), "spatial face/button/dpad mapping");
        require(read<uint32_t>(latest(p1), 0x28) & 1, "connected npad attribute");
        require(source->key(42, test.code, false), "mapped key up");
        services::hid_sample_once();
        require(read<uint64_t>(latest(p1), 0x10) == 0, "released key neutral");
    }
    const auto* ring = p1 + 0x28;
    require(read<uint64_t>(ring, 0x18) == 16 && read<uint64_t>(latest(p1), 8) > 17,
            "sampling wraps the ring without corrupting layout");

    require(source->motion(42, {-1, -1, 1, 1, 1, 1, -1, 1}), "Android axes accepted");
    services::hid_sample_once();
    const auto* sample = latest(p1);
    require(read<int32_t>(sample, 0x18) == -32767 && read<int32_t>(sample, 0x1c) == 32767
            && read<int32_t>(sample, 0x20) == 32767 && read<int32_t>(sample, 0x24) == -32767,
            "signed full-range sticks, positive-up inversion");
    const uint64_t expected = (1ull<<8)|(1ull<<9)|(1ull<<12)|(1ull<<15)
                            |(1ull<<16)|(1ull<<17)|(1ull<<22)|(1ull<<23);
    require(read<uint64_t>(sample, 0x10) == expected, "trigger threshold, hat diagonals and service stick pseudo-buttons");
    const auto* system = latest(p1, 0x1408);
    require(read<uint64_t>(system, 0x10) == expected, "production SystemExt mirror");
    const auto* six = latest(p1, 0x1758, 0x68, 0x10);
    require(read<uint32_t>(six, 0x60) == 0, "unsupported Android six-axis not advertised connected");

    source->key(42, 104, true);
    source->key(42, 21, true);
    source->motion(42, {});
    services::hid_sample_once();
    require(read<uint64_t>(latest(p1), 0x10) == ((1ull<<8)|(1ull<<12)),
            "axis release does not erase digital trigger/dpad");
    source->motion(42, {0,0,0,0,1,0,-1,0});
    source->key(42, 104, false);
    source->key(42, 21, false);
    services::hid_sample_once();
    require(read<uint64_t>(latest(p1), 0x10) == ((1ull<<8)|(1ull<<12)),
            "key release does not erase analog trigger/hat");
    source->motion(42, {std::numeric_limits<float>::quiet_NaN(), 4, -4,
                       std::numeric_limits<float>::infinity(), 0.5f, -1, 0, 0});
    services::hid_sample_once();
    sample = latest(p1);
    require(read<int32_t>(sample, 0x18) == 0 && read<int32_t>(sample, 0x1c) == -32767
            && read<int32_t>(sample, 0x20) == -32767 && read<int32_t>(sample, 0x24) == 0,
            "nonfinite axes neutralized and out-of-range values clamped");
    require(!(read<uint64_t>(sample, 0x10) & ((1ull<<8)|(1ull<<9))), "trigger edge and negative values released");

    for (const auto state : {std::pair{true, false}, std::pair{false, true}}) {
        source->key(42, 97, true);
        source->lifecycle(state.first, state.second);
        source->key(42, 96, true);  // late queued event must not survive resume
        source->motion(42, {1,1,1,1,1,1,1,1});
        services::hid_sample_once();
        require(read<uint32_t>(p1) == 0 && read<uint64_t>(latest(p1), 0x10) == 0
                && read<uint32_t>(latest(p1), 0x28) == 0, "focus/pause disconnect and neutralize");
        require(read<uint8_t>(call(server, 211, left).raw.data(), 16) == 0,
                "mounted metadata follows focus/pause disconnect");
        source->lifecycle(true, true);
        services::hid_sample_once();
        require(read<uint32_t>(p1) == 1 && read<uint64_t>(latest(p1), 0x10) == 0
                && read<int32_t>(latest(p1), 0x18) == 0, "resume never resurrects held state");
    }
    source->key(42, 97, true);
    source->disconnect(42);
    require(!source->key(42, 97, true), "removed device cannot resurrect itself");
    services::hid_sample_once();
    require(read<uint32_t>(p1) == 0 && read<uint64_t>(latest(p1), 0x10) == 0, "disconnect clears shared sample");
    for (int id = 100; id < 108; ++id) require(source->connect(id), "eight independent player slots");
    require(!source->connect(108) && source->connect(103), "capacity rejected and duplicate connect idempotent");
    source->key(107, 108, true);
    services::hid_sample_once();
    const auto* p8 = p1 + 7 * 0x5000;
    require(read<uint64_t>(latest(p8), 0x10) == (1ull<<10), "eighth player independent shared-memory entry");
    require(read<uint32_t>(p1 + 8 * 0x5000) == 0 && read<uint32_t>(p1 + 9 * 0x5000) == 0,
            "external gamepad is not silently duplicated as handheld/other");
    source->disconnect(100);
    require(source->connect(108), "removed slot reusable");
    call(server, 100, 4);  // guest supports only JoyDual, not a license to impersonate it
    services::hid_sample_once();
    require(read<uint32_t>(p8) == 0 && read<uint64_t>(latest(p8), 0x10) == 0,
            "service respects guest style mask");
    call(server, 100, 1);

    auto legacy = std::make_shared<hid::ManualInputSource>();
    legacy->connect(0, hid::NpadStyle::FullKey);
    hid::set_input_source(legacy);
    call(server, 62, 0, nxrt::kernel::kNotImplemented);
    uint32_t legacy_server = 0;
    require(nxrt::ipc::connect_named_port("hid", &legacy_server) == 0 && legacy_server, "connect legacy-policy service");
    auto legacy_sensor = call(legacy_server, 62);
    require(legacy_sensor.copy.size() == 1 && legacy_sensor.copy[0] == 0,
            "legacy/Windows zero-handle compatibility remains unchanged");
    auto legacy_vibration = call(legacy_server, 203);
    require(legacy_vibration.move.size() == 1, "legacy vibration-list creation remains available");
    hid::set_input_source(source);
    call(legacy_vibration.move[0], 0);
    send_vibration(legacy_server, left, single);  // Latch policy on a formerly legacy server.
    require(sink_calls == 0, "legacy server cannot forward vibration after selecting Android policy");
    hid::set_input_source(legacy);
    send_vibration(server, left, single);
    send_vibration(legacy_server, left, single);
    dispatch(server, batch);
    require(sink_calls == 0, "latched Android sessions cannot regain rumble after source replacement");
    call(legacy_vibration.move[0], 0);
    nxrt::kernel::handle_close(legacy_vibration.move[0]);
    nxrt::kernel::handle_close(legacy_server);
    uint32_t unrestricted_server = 0;
    require(nxrt::ipc::connect_named_port("hid", &unrestricted_server) == 0, "connect unchanged legacy vibration service");
    send_vibration(unrestricted_server, left, single);
    require(sink_calls == 1, "new legacy sessions preserve upstream physical sink forwarding");
    nxrt::kernel::handle_close(unrestricted_server);
    hid::set_vibration_sink(nullptr);
    services::hid_sample_once();
    require(read<uint32_t>(latest(p1, 0x1758, 0x68, 0x10), 0x60) == 1,
            "legacy Windows/manual stationary six-axis behavior preserved");
    hid::set_input_source(nullptr);
    source->clear();
    services::hid_reset();  // joins the real sampler before memory teardown
    auto reset_declaration = call(server, 129);
    require(read<uint64_t>(reset_declaration.raw.data(), 16) == 0,
            "HID reset clears retained handheld activation declaration");
    require_vibration(server, left, {});
    require(read<uint8_t>(call(server, 205).raw.data(), 16) == 1, "HID reset restores vibration permission");
    pointer_range = call(server, 3133);
    require(read<int32_t>(pointer_range.raw.data(), 16) == 1920
            && read<int32_t>(pointer_range.raw.data(), 20) == 1080, "HID reset restores pointer range defaults");
    require(read<uint8_t>(call(server, 211, left).raw.data(), 16) == 0, "HID reset clears mounted connectivity");
    call(vibration_list.move[0], 0);
    nxrt::kernel::handle_close(vibration_list.move[0]);
    nxrt::kernel::handle_close(resource);
    nxrt::kernel::handle_close(server);
    nxrt::kernel::handle_close(get_memory.copy[0]);
    require(nxrt::mem::shared_unmap(memory->host, memory->size, guest), "unmap guest shared-memory alias");
    memory.reset();
    nxrt::ipc::registry_reset();
    nxrt::kernel::kernel_reset();
    nxrt::mem::shutdown();
    std::puts("PASS: synthetic Android events -> production HIPC HID -> guest shared-memory layout; no physical-device claim");
}
