// SPDX-License-Identifier: GPL-3.0-or-later
#include "nxrt/audio_sink.h"
#include "nxrt/config.h"
#include "nxrt/lifecycle.h"
#include "nxrt/memory.h"
#include "svc_test_util.h"
#include "test_framework.h"
#include "../../runtime/src/services/audren/Dsp/Command/PcmInt16DataSourceCommandVersion1.h"
#include "../../runtime/src/services/audren/Dsp/Command/DeviceSinkCommand.h"
#include "../../runtime/src/services/audren/Dsp/Command/VolumeCommand.h"
#include "../../runtime/src/services/audren/Dsp/Command/MixCommand.h"
#include "../../runtime/src/services/audren/Integration/HostAudioDevice.h"
#include "../../runtime/src/services/audren/Server/BehaviourInfo.h"
#include "../../runtime/src/services/services_internal.h"
#include <algorithm>
#include <atomic>
#include <chrono>
#include <array>
#include <fstream>
#include <limits>
#include <thread>

NXTEST_GROUP(android_audio)

NXTEST(native_update_revision_is_a_number_not_a_magic) {
    using nxrt::audren::BehaviourInfo;
    constexpr int32_t init = BehaviourInfo::ProcessRevision;
    constexpr int32_t update = init | (1 << 21);
    CHECK(BehaviourInfo::CheckValidRevision(update));
    CHECK_EQ(BehaviourInfo::GetRevisionNumber(init), BehaviourInfo::GetRevisionNumber(update));
    CHECK(!BehaviourInfo::CheckValidRevision(init ^ 1));
    CHECK(!BehaviourInfo::CheckValidRevision(0));
    CHECK(!BehaviourInfo::CheckValidRevision(BehaviourInfo::BaseRevisionMagic));
}

namespace {
uint64_t hash_pcm(uint64_t hash, const int16_t* samples, size_t count) {
    for (size_t i = 0; i < count; ++i) {
        const uint16_t value = static_cast<uint16_t>(samples[i]);
        hash = (hash ^ (value & 255u)) * 1099511628211ull;
        hash = (hash ^ (value >> 8)) * 1099511628211ull;
    }
    return hash;
}
class CaptureSink final : public nxrt::audio::AudioSink {
public:
    bool open(uint32_t rate, uint32_t ch) override { return rate == 48000 && ch == 2; }
    void close() override {}
    uint32_t write(const int16_t* pcm, uint32_t frames) override {
        samples.insert(samples.end(), pcm, pcm + frames * 2);
        return frames;
    }
    uint32_t queued_frames() override { return 0; }
    const char* name() const override { return "offline-capture"; }
    std::vector<int16_t> samples;
};
class ControlledSink final : public nxrt::audio::AudioSink {
public:
    bool open(uint32_t, uint32_t) override { return open_ok; }
    void close() override {}
    uint32_t write(const int16_t* pcm, uint32_t frames) override {
        std::lock_guard lock(mutex);
        const uint32_t take = std::min(frames, 48u - queued);
        samples.insert(samples.end(), pcm, pcm + take * 2);
        queued += take;
        return take;
    }
    uint32_t queued_frames() override { std::lock_guard lock(mutex); return queued; }
    bool has_device_clock() const override { return true; }
    uint64_t generation() const override { return epoch.load(); }
    const char* name() const override { return "controlled-device"; }
    void consume() { std::lock_guard lock(mutex); queued = 0; }
    void reconnect() {
        std::lock_guard lock(mutex);
        queued = 0;
        samples.clear();
        ++epoch;
    }
    std::mutex mutex;
    bool open_ok = true;
    uint32_t queued = 0;
    std::vector<int16_t> samples;
    std::atomic<uint64_t> epoch{1};
};
}

NXTEST(synthetic_pcm_command_list_mixes_through_real_host_device_to_wav) {
    using namespace nxrt;
    using namespace nxrt::audren;
    constexpr uint32_t frames = 48000, block = 240;
    std::vector<int16_t> source(frames), expected(frames * 2);
    for (uint32_t i = 0; i < frames; ++i) {
        source[i] = static_cast<int16_t>((static_cast<int>(i % 1024) - 512) * 32);
        expected[i * 2] = source[i] / 2;
        expected[i * 2 + 1] = -source[i] / 2;
    }
    auto capture = std::make_shared<CaptureSink>();
    audio::set_host_active(true);
    audio::set_sink(audio::make_wav_tee(capture, "synthetic-audren.wav"));
    HostAudioDevice device(48000, 2);
    std::vector<float> mix(block * 2, 0.0f);
    CommandList list(Span<float>(mix), block, 48000, 1, 1);
    VoiceState state{};
    state.is_wave_buffer_valid[0] = true;
    auto decode = std::make_unique<PcmInt16DataSourceCommandVersion1>();
    decode->Enabled = true;
    decode->SampleRate = 48000;
    decode->ChannelCount = 1;
    decode->Pitch = 1.0f;
    decode->State = Span<VoiceState>(&state, 1);
    decode->DecodingBehaviour_ = DecodingBehaviour::SkipPitchAndSampleRateConversion;
    decode->WaveBuffers[0].buffer = reinterpret_cast<uint64_t>(source.data());
    decode->WaveBuffers[0].buffer_size = source.size() * sizeof(int16_t);
    decode->WaveBuffers[0].end_sample_offset = frames;
    decode->WaveBuffers[0].is_end_of_stream = true;
    list.AddCommand(std::move(decode));
    auto volume = std::make_unique<VolumeCommand>();
    volume->Initialize(0.5f, 0, 1);
    list.AddCommand(std::move(volume));
    auto right = std::make_unique<MixCommand>();
    right->Initialize(0, 1, 2, -1.0f);
    list.AddCommand(std::move(right));
    auto output = std::make_unique<DeviceSinkCommand>();
    output->Enabled = true;
    output->InputCount = 2;
    output->InputBufferIndices = {0, 1};
    output->Buffers = Span<float>(mix);
    list.AddCommand(std::move(output));
    for (uint32_t i = 0; i < frames / block; ++i) {
        list.ClearBuffers();
        list.Process(&device);
    }
    audio::set_sink(nullptr); // close/flush the WAV worker before reading its header
    REQUIRE(capture->samples.size() == expected.size());
    CHECK(capture->samples == expected);
    const uint64_t expected_hash = hash_pcm(14695981039346656037ull, expected.data(), expected.size());
    const uint64_t actual_hash = hash_pcm(14695981039346656037ull, capture->samples.data(), capture->samples.size());
    CHECK_EQ(actual_hash, expected_hash);
    std::ifstream wav("synthetic-audren.wav", std::ios::binary | std::ios::ate);
    REQUIRE(wav.good());
    CHECK_EQ(static_cast<uint64_t>(wav.tellg()), 44ull + frames * 4ull);
    std::printf("    actual audren PCM16 decode/volume/mix/device -> WAV: %u frames, FNV1a64=%016llx\n",
                frames, static_cast<unsigned long long>(actual_hash));
}

NXTEST(pause_freezes_the_simulated_device_and_rejects_writes) {
    auto sink = nxrt::audio::make_paced_sink();
    REQUIRE(sink->open(48000, 2));
    int16_t pcm[480 * 2]{};
    REQUIRE(sink->write(pcm, 480) == 480);
    sink->set_active(false);
    const auto queue = sink->queued_frames();
    std::this_thread::sleep_for(std::chrono::milliseconds(25));
    CHECK_EQ(sink->queued_frames(), queue);
    CHECK_EQ(sink->write(pcm, 480), 0u);
    sink->set_active(true);
    std::this_thread::sleep_for(std::chrono::milliseconds(20));
    CHECK_EQ(sink->queued_frames(), 0u);
    CHECK_EQ(sink->stats().underruns, 1ull);
}

NXTEST(audio_user_manager_and_unsupported_capture_are_real_services) {
    using namespace nxrt;
    services::register_audio();
    auto user = ipc::make_service("aud:u");
    REQUIRE(user != nullptr);
    ipc::Request req;
    ipc::Response rsp;
    req.cmd = 2;
    REQUIRE(user->handle(req, rsp) == 0);
    REQUIRE(rsp.out_objects.size() == 1);
    CHECK_EQ(rsp.out_objects[0]->name(), std::string("audren:u"));
    req.cmd = 0;
    rsp = {};
    REQUIRE(user->handle(req, rsp) == 0);
    REQUIRE(rsp.out_objects.size() == 1);
    std::array<char, 256> input_names{};
    for (uint32_t command : {0u, 2u, 4u}) {
        ipc::Request list;
        list.cmd = command;
        list.b.push_back({reinterpret_cast<uint64_t>(input_names.data()), input_names.size()});
        ipc::Response names;
        REQUIRE(rsp.out_objects[0]->handle(list, names) == 0);
        REQUIRE(names.out.size() >= sizeof(uint32_t));
        uint32_t count = UINT32_MAX;
        std::memcpy(&count, names.out.data(), sizeof(count));
        CHECK_EQ(count, 0u);
    }
    req.cmd = 1;
    ipc::Response capture;
    CHECK_EQ(rsp.out_objects[0]->handle(req, capture), (513u << 9) | 153u);
    CHECK(capture.out_objects.empty());
    services::audio_reset();
}

NXTEST(device_controls_reject_unsupported_notifications_and_unapplied_gain) {
    using namespace nxrt;
    services::register_audio();
    auto manager = ipc::make_service("audren:u");
    REQUIRE(manager != nullptr);
    ipc::Request open;
    open.cmd = 2;
    ipc::Response opened;
    REQUIRE(manager->handle(open, opened) == 0);
    REQUIRE(opened.out_objects.size() == 1);
    auto device = opened.out_objects[0];
    for (uint32_t command : {15u, 16u, 17u}) {
        ipc::Request req;
        req.cmd = command;
        ipc::Response rsp;
        CHECK_EQ(device->handle(req, rsp), (513u << 9) | 153u);
        CHECK(rsp.out_copy.empty());
        CHECK(rsp.out_objects.empty());
    }
    constexpr char name[] = "AudioBuiltInSpeakerOutput";
    for (uint32_t setter : {1u, 7u}) {
        float gain = 0.5f;
        ipc::Request req;
        req.cmd = setter;
        req.in = reinterpret_cast<const uint8_t*>(&gain);
        req.in_size = sizeof(gain);
        req.a.push_back({reinterpret_cast<uint64_t>(name), sizeof(name)});
        ipc::Response rejected;
        CHECK_EQ(device->handle(req, rejected), (513u << 9) | 153u);
        gain = 1.0f;
        ipc::Response unity;
        CHECK_EQ(device->handle(req, unity), 0u);
        req.cmd = setter + 1;
        ipc::Response queried;
        REQUIRE(device->handle(req, queried) == 0);
        REQUIRE(queried.out.size() >= sizeof(float));
        float actual = 0;
        std::memcpy(&actual, queried.out.data(), sizeof(actual));
        CHECK_EQ(actual, 1.0f);
    }
    constexpr char unavailable[] = "AudioUsbDeviceOutput";
    ipc::Request unknown;
    unknown.cmd = 2;
    unknown.a.push_back({reinterpret_cast<uint64_t>(unavailable), sizeof(unavailable)});
    ipc::Response missing;
    CHECK_EQ(device->handle(unknown, missing), (1u << 9) | 153u);
    services::audio_reset();
}

namespace {
struct DeviceEventEnvironment {
    DeviceEventEnvironment() {
        nxrt::config_clear();
        nxrt::ipc::registry_reset();
        nxrt::kernel::kernel_reset();
        CHECK(nxrt::mem::init());
        nxrt::svc_init();
        nxrt::services::audio_reset();
        nxrt::services::register_audio();
    }
    ~DeviceEventEnvironment() {
        nxrt::lifecycle::set_suspended(false);
        nxrt::services::audio_reset();
        nxrt::ipc::registry_reset();
        nxrt::kernel::kernel_reset();
        nxrt::mem::shutdown();
        nxrt::config_clear();
    }
};

uint32_t event_svc(uint32_t number, uint32_t handle) {
    Ctx context{};
    context.x[0] = handle;
    nxrt::svc_dispatch(&context, number);
    return static_cast<uint32_t>(context.x[0]);
}

uint32_t wait_device_event(uint64_t list, int64_t timeout) {
    Ctx context{};
    context.x[1] = list;
    context.x[2] = 1;
    context.x[3] = static_cast<uint64_t>(timeout);
    nxrt::svc_dispatch(&context, 0x18);
    return static_cast<uint32_t>(context.x[0]);
}

template<class Fn> bool await_device_wait(Fn predicate) {
    const auto limit = std::chrono::steady_clock::now() + std::chrono::seconds(5);
    while (!predicate()) {
        if (std::chrono::steady_clock::now() >= limit) return false;
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    return true;
}
}

NXTEST(device_event_ipc_returns_shared_unsignaled_read_handles_without_device_changes) {
    using namespace nxrt;
    DeviceEventEnvironment environment;
    auto manager = nxsvc::connect("audren:u");
    REQUIRE(manager.valid());
    auto device = manager.sub(manager.call(2, nxsvc::Args().u64(0)));
    auto other_device = manager.sub(manager.call(2, nxsvc::Args().u64(0)));
    REQUIRE(device.valid() && other_device.valid());
    const uint64_t list = mem::alloc_kernel(mem::kPage);
    REQUIRE(list);
    std::array<std::shared_ptr<kernel::EventState>, 3> states;
    const uint32_t commands[] = {4, 11, 12};
    for (size_t i = 0; i < std::size(commands); ++i) {
        const auto before = kernel::handle_count();
        const auto reply = device.call(commands[i], nxsvc::Args().u64(0));
        REQUIRE(reply.ok() && reply.copy.size() == 1);
        CHECK(reply.move.empty() && reply.objects.empty());
        CHECK(std::all_of(reply.out.begin(), reply.out.end(), [](uint8_t b) { return b == 0; }));
        CHECK_EQ(kernel::handle_count(), before + 1);
        const uint32_t handle = reply.copy[0];
        auto event = kernel::handle_as<kernel::KEvent>(handle);
        REQUIRE(event != nullptr);
        CHECK(!event->writable && !event->signaled());
        states[i] = event->state;
        CHECK(mem::copy_to_guest(list, &handle, sizeof handle));
        CHECK_EQ(wait_device_event(list, 0), kernel::kTimedOut);
        CHECK_EQ(event_svc(0x11, handle), kernel::kInvalidHandle);
        CHECK_EQ(event_svc(0x17, handle), kernel::kInvalidState);
        CHECK_EQ(event_svc(0x12, handle), kernel::kOk);
        const auto alias = other_device.call(commands[i], nxsvc::Args().u64(0));
        REQUIRE(alias.ok() && alias.copy.size() == 1);
        auto copy = kernel::handle_as<kernel::KEvent>(alias.copy[0]);
        REQUIRE(copy != nullptr);
        CHECK(alias.copy[0] != handle && copy->state == event->state && !copy->writable);
        CHECK_EQ(event_svc(0x16, handle), kernel::kOk);
        const uint32_t remaining = alias.copy[0];
        CHECK(mem::copy_to_guest(list, &remaining, sizeof remaining));
        CHECK_EQ(wait_device_event(list, 0), kernel::kTimedOut);
        CHECK_EQ(event_svc(0x16, remaining), kernel::kOk);
        CHECK_EQ(kernel::handle_count(), before);
    }
    CHECK(states[0] != states[1] && states[0] != states[2] && states[1] != states[2]);
    // Closing service sessions/resetting their state cannot revoke a copied event.
    const auto reply = device.call(12, nxsvc::Args().u64(0));
    REQUIRE(reply.ok() && reply.copy.size() == 1);
    const uint32_t retained = reply.copy[0];
    device.close();
    other_device.close();
    manager.close();
    services::audio_reset();
    CHECK(mem::copy_to_guest(list, &retained, sizeof retained));
    CHECK_EQ(wait_device_event(list, 0), kernel::kTimedOut);
    CHECK_EQ(event_svc(0x16, retained), kernel::kOk);
    CHECK_EQ(kernel::handle_count(), size_t{0});
}

NXTEST(device_output_event_wait_cancels_through_lifecycle_without_fabricated_signal) {
    using namespace nxrt;
    namespace life = lifecycle;
    DeviceEventEnvironment environment;
    auto manager = nxsvc::connect("audren:u");
    auto device = manager.sub(manager.call(2, nxsvc::Args().u64(0)));
    REQUIRE(device.valid());
    const auto reply = device.call(12, nxsvc::Args().u64(0));
    REQUIRE(reply.ok() && reply.copy.size() == 1);
    const uint32_t handle = reply.copy[0];
    auto event = kernel::handle_as<kernel::KEvent>(handle);
    REQUIRE(event != nullptr);
    const uint64_t list = mem::alloc_kernel(mem::kPage);
    REQUIRE(list && mem::copy_to_guest(list, &handle, sizeof handle));
    std::atomic<uint32_t> waiter{0}, result{~0u};
    std::thread worker([&] {
        waiter = kernel::main_thread_adopt(0x8000, "audio-device-wait");
        if (!waiter.load()) return;
        result = wait_device_event(list, -1);
        kernel::main_thread_release();
    });
    const bool waiting = await_device_wait([] { return life::snapshot().waiting == 1; });
    const auto generation = life::set_suspended(true);
    const bool suspended = life::wait_suspended(generation, 5000);
    const auto cancelled = event_svc(0x19, waiter.load());
    const bool parked = await_device_wait([] { return life::snapshot().parked == 1; });
    const bool withheld = result.load() == ~0u;
    life::set_suspended(false);
    worker.join();
    CHECK(waiting && suspended && parked && withheld);
    CHECK_EQ(cancelled, kernel::kOk);
    CHECK_EQ(result.load(), kernel::kCancelled);
    CHECK(!event->signaled());
    CHECK_EQ(wait_device_event(list, 0), kernel::kTimedOut);
    CHECK_EQ(event_svc(0x16, handle), kernel::kOk);
    CHECK_EQ(life::snapshot().participants, size_t{0});
}

NXTEST(device_event_handle_exhaustion_returns_error_without_zero_copy_handle) {
    using namespace nxrt;
    DeviceEventEnvironment environment;
    auto manager = nxsvc::connect("audren:u");
    auto device = manager.sub(manager.call(2, nxsvc::Args().u64(0)));
    REQUIRE(device.valid());
    auto filler = std::make_shared<kernel::KEvent>();
    std::vector<uint32_t> handles;
    while (const auto handle = kernel::handle_add(filler)) handles.push_back(handle);
    REQUIRE(!handles.empty());
    for (uint32_t command : {4u, 11u, 12u}) {
        const auto reply = device.call(command, nxsvc::Args().u64(0));
        CHECK_EQ(reply.svc_rc, kernel::kOk);
        CHECK_EQ(reply.result, kernel::kOutOfHandles);
        CHECK(reply.copy.empty() && reply.move.empty() && reply.objects.empty());
    }
    kernel::handle_close(handles.back());
    handles.pop_back();
    const auto recovered = device.call(12, nxsvc::Args().u64(0));
    REQUIRE(recovered.ok() && recovered.copy.size() == 1 && recovered.copy[0]);
    CHECK_EQ(event_svc(0x16, recovered.copy[0]), kernel::kOk);
    for (const auto handle : handles) kernel::handle_close(handle);
}

NXTEST(renderer_mode_and_device_revision_are_validated_at_the_manager_boundary) {
    using namespace nxrt;
    using namespace nxrt::audren;
    services::register_audio();
    auto manager = ipc::make_service("audren:u");
    REQUIRE(manager != nullptr);
    AudioRendererConfiguration cfg{};
    cfg.sample_rate = 48000;
    cfg.sample_count = 240;
    cfg.mix_buffer_count = 4;
    cfg.sink_count = 1;
    cfg.revision = BehaviourInfo::ProcessRevision;
    cfg.execution_mode = server::AudioRendererExecutionMode::Manual;
    cfg.rendering_device = server::AudioRendererRenderingDevice::Dsp;
    std::array<uint8_t, 0x50> args{};
    std::memcpy(args.data(), &cfg, sizeof(cfg));
    ipc::Request req;
    req.in = args.data();
    req.in_size = args.size();
    for (uint32_t command : {0u, 1u, 3u}) {
        req.cmd = command;
        ipc::Response rsp;
        CHECK_EQ(manager->handle(req, rsp), (513u << 9) | 153u);
        CHECK(rsp.out_objects.empty());
    }
    cfg.execution_mode = server::AudioRendererExecutionMode::Auto;
    cfg.rendering_device = server::AudioRendererRenderingDevice::Cpu;
    std::memcpy(args.data(), &cfg, sizeof(cfg));
    req.cmd = 0;
    ipc::Response cpu;
    CHECK_EQ(manager->handle(req, cpu), (513u << 9) | 153u);
    cfg.rendering_device = server::AudioRendererRenderingDevice::Dsp;
    cfg.revision = BehaviourInfo::BaseRevisionMagic + (16 << 24);
    std::memcpy(args.data(), &cfg, sizeof(cfg));
    ipc::Response rev16;
    CHECK_EQ(manager->handle(req, rev16), (2u << 9) | 153u);
    struct DeviceArgs { uint32_t revision, padding; uint64_t aruid; };
    DeviceArgs device_args{static_cast<uint32_t>(BehaviourInfo::ProcessRevision) | (1u << 21), 0, UINT64_MAX};
    req.cmd = 4;
    req.in = reinterpret_cast<const uint8_t*>(&device_args);
    req.in_size = sizeof(device_args);
    ipc::Response device;
    REQUIRE(manager->handle(req, device) == 0); // revision is at 0, not in aruid at 8
    CHECK_EQ(device.out_objects.size(), size_t{1});
    device_args.revision = static_cast<uint32_t>(cfg.revision);
    device_args.aruid = BehaviourInfo::ProcessRevision;
    ipc::Response unsupported;
    CHECK_EQ(manager->handle(req, unsupported), (2u << 9) | 153u);
    CHECK(unsupported.out_objects.empty());
    req.in_size = sizeof(uint32_t);
    ipc::Response truncated;
    CHECK_EQ(manager->handle(req, truncated), (513u << 9) | 153u);
    services::audio_reset();
}

NXTEST(audout_partial_writes_pause_and_reconnect_never_fabricate_played_buffers) {
    using namespace nxrt;
    const bool own_memory = !mem::initialised();
    REQUIRE(mem::init());
    struct Cleanup {
        bool memory;
        ~Cleanup() {
            services::audio_reset();
            audio::set_host_active(true);
            audio::set_sink(nullptr);
            if (memory) mem::shutdown();
        }
    } cleanup{own_memory};
    const uint64_t page = mem::alloc_kernel(0x1000);
    REQUIRE(page != 0);
    auto* bytes = reinterpret_cast<uint8_t*>(page);
    struct OutDesc { uint64_t next, buffer, capacity, size, offset; };
    auto* desc = reinterpret_cast<OutDesc*>(bytes);
    auto* pcm = reinterpret_cast<int16_t*>(bytes + 0x100);
    constexpr uint32_t frames = 192;
    for (uint32_t i = 0; i < frames * 2; ++i)
        pcm[i] = static_cast<int16_t>((i & 1) ? -static_cast<int>(i + 1) : static_cast<int>(i + 1));
    *desc = {0, page + 0x100, frames * 4, frames * 4, 0};
    auto manager = services::audio_out_manager();
    const uint32_t format[2] = {48000, 2};
    ipc::Request open;
    open.cmd = 1;
    open.in = reinterpret_cast<const uint8_t*>(format);
    open.in_size = sizeof(format);
    ipc::Response opened;
    REQUIRE(manager->handle(open, opened) == 0);
    REQUIRE(opened.out_objects.size() == 1);
    auto stream = opened.out_objects[0];
    auto call = [&](uint32_t command) {
        ipc::Request req;
        req.cmd = command;
        ipc::Response rsp;
        const uint32_t result = stream->handle(req, rsp);
        return std::pair{result, std::move(rsp)};
    };
    float gain = 0.5f;
    ipc::Request volume;
    volume.cmd = 12;
    volume.in = reinterpret_cast<const uint8_t*>(&gain);
    volume.in_size = sizeof(gain);
    ipc::Response set_gain;
    REQUIRE(stream->handle(volume, set_gain) == 0);
    for (float invalid : {-1.0f, 1.5f, std::numeric_limits<float>::quiet_NaN()}) {
        gain = invalid;
        ipc::Response rejected;
        CHECK_EQ(stream->handle(volume, rejected), (2u << 9) | 153u);
    }
    const auto volume_reply = call(13);
    float actual_gain = 0;
    REQUIRE(volume_reply.second.out.size() >= sizeof(actual_gain));
    std::memcpy(&actual_gain, volume_reply.second.out.data(), sizeof(actual_gain));
    CHECK_EQ(actual_gain, 0.5f);
    auto failed = std::make_shared<ControlledSink>();
    failed->open_ok = false;
    audio::set_sink(failed);
    CHECK_EQ(call(1).first, (2u << 9) | 153u); // Start fails before spawning a playback thread
    auto output = std::make_shared<ControlledSink>();
    audio::set_sink(output);
    REQUIRE(call(1).first == 0);
    ipc::Response second_opened;
    REQUIRE(manager->handle(open, second_opened) == 0);
    REQUIRE(second_opened.out_objects.size() == 1);
    ipc::Request second_start;
    second_start.cmd = 1;
    ipc::Response second_started;
    CHECK_EQ(second_opened.out_objects[0]->handle(second_start, second_started), (2u << 9) | 153u);
    const uint64_t tag = 0x1234;
    ipc::Request append;
    append.cmd = 3;
    append.in = reinterpret_cast<const uint8_t*>(&tag);
    append.in_size = sizeof(tag);
    append.a.push_back({page, sizeof(OutDesc)});
    ipc::Response appended;
    desc->buffer = 1; // unmapped samples are an error, not fabricated silence
    CHECK_EQ(stream->handle(append, appended), (2u << 9) | 153u);
    desc->buffer = page + 0x100;
    REQUIRE(stream->handle(append, appended) == 0);
    for (int i = 0; i < 100 && !output->queued_frames(); ++i)
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    REQUIRE(output->queued_frames() != 0);
    audio::set_host_active(false);
    const auto played_before = call(10);
    uint64_t played = UINT64_MAX;
    REQUIRE(played_before.second.out.size() >= sizeof(played));
    std::memcpy(&played, played_before.second.out.data(), sizeof(played));
    CHECK_EQ(played, 0ull);
    ipc::Request released;
    released.cmd = 5;
    released.b.push_back({page + 0x80, sizeof(uint64_t)});
    ipc::Response pending;
    REQUIRE(stream->handle(released, pending) == 0);
    uint32_t released_count = UINT32_MAX;
    REQUIRE(pending.out.size() >= sizeof(released_count));
    std::memcpy(&released_count, pending.out.data(), sizeof(released_count));
    CHECK_EQ(released_count, 0u);
    output->reconnect(); // previously queued PCM was lost, and must be replayed
    std::this_thread::sleep_for(std::chrono::milliseconds(15));
    CHECK_EQ(output->queued_frames(), 0u);
    audio::set_host_active(true);
    for (int i = 0; i < 300; ++i) {
        output->consume();
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
        auto rsp = call(10);
        if (rsp.second.out.size() >= sizeof(played)) std::memcpy(&played, rsp.second.out.data(), sizeof(played));
        if (played == frames) break;
    }
    CHECK_EQ(played, static_cast<uint64_t>(frames));
    ipc::Response completed;
    REQUIRE(stream->handle(released, completed) == 0);
    REQUIRE(completed.out.size() >= sizeof(released_count));
    std::memcpy(&released_count, completed.out.data(), sizeof(released_count));
    CHECK_EQ(released_count, 1u);
    CHECK_EQ(*reinterpret_cast<uint64_t*>(page + 0x80), tag);
    {
        std::lock_guard lock(output->mutex);
        REQUIRE(output->samples.size() == frames * 2);
        for (size_t i = 0; i < output->samples.size(); ++i)
            CHECK_EQ(output->samples[i], static_cast<int16_t>(static_cast<float>(pcm[i]) * actual_gain));
    }
    CHECK_EQ(call(2).first, 0u);
    stream->on_close();
}
