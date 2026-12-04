// SPDX-License-Identifier: GPL-3.0-or-later
#include "fake_aaudio.h"
#include "../pcm_ring.h"
#include "nxrt/audio_sink.h"
#include "nxrt/config.h"
#include "test_framework.h"
#include <thread>
#include <vector>

NXTEST_GROUP(aaudio_boundary)
using namespace nxrt::audio;

NXTEST(android_auto_selection_never_substitutes_a_successful_null_sink) {
    nxrt::config_set("audio", "stats_interval", "0");
    nxrt::config_set("audio", "sink", "auto");
    set_sink(nullptr);
    auto output = sink();
    CHECK_EQ(std::string(output->name()), std::string("aaudio"));
    fake_aaudio::fail_open = true;
    CHECK(!output->open(48000, 2));
    CHECK_EQ(std::string(sink()->name()), std::string("aaudio"));
    fake_aaudio::fail_open = false;
    set_sink(nullptr);
    nxrt::config_clear();
}

NXTEST(aaudio_rejects_failed_or_inexact_negotiation_without_null_fallback) {
    using namespace fake_aaudio;
    auto sink = make_aaudio_sink();
    fail_open = true;
    CHECK(!sink->open(48000, 2));
    CHECK(!sink->available());
    CHECK_EQ(sink->stats().sample_rate, 0u);
    fail_open = false;
    forced_format = 2;
    CHECK(!sink->open(48000, 2));
    CHECK(stream == nullptr);
    forced_format = 0;
    forced_rate = 44100;
    CHECK(!sink->open(48000, 2));
    forced_rate = 0;
    forced_channels = 1;
    CHECK(!sink->open(48000, 2));
    forced_channels = 0;
    fail_start = true;
    CHECK(!sink->open(48000, 2));
    fail_start = false;
    CHECK(!sink->open(48000, 1));
    CHECK(!sink->open(0, 2));
}

NXTEST(aaudio_callback_is_bounded_counts_starvation_and_reports_device_clock) {
    auto sink = make_aaudio_sink();
    set_master_volume(0.5f);
    REQUIRE(sink->open(48000, 2));
    CHECK(!sink->open(44100, 2)); // cannot reinterpret another active stream's PCM
    CHECK_EQ(sink->stats().sample_rate, 48000u);
    std::vector<int16_t> pcm(6000 * 2, 2000), out(3000 * 2);
    CHECK_EQ(sink->write(pcm.data(), 6000), 5760u); // fixed 120 ms capacity
    auto* stream = fake_aaudio::stream;
    stream->data(stream, stream->data_context, out.data(), 3000);
    CHECK_EQ(out[0], 1000);
    stream->data(stream, stream->data_context, out.data(), 3000);
    CHECK_EQ(out[2759 * 2], 1000);
    CHECK_EQ(out[2760 * 2], 0);
    stream->data(stream, stream->data_context, out.data(), 3000);
    CHECK_EQ(sink->stats().underruns, 1ull); // dry stretch, not one per callback
    stream->written = 960;
    stream->read = 480;
    stream->xruns = 3;
    const auto stats = sink->stats();
    CHECK_EQ(stats.frames_accepted, 5760ull);
    CHECK_EQ(stats.frames_dropped, 240ull);
    CHECK_EQ(stats.channels, 2u);
    CHECK_EQ(stats.device_xruns, 3u);
    CHECK_EQ(stats.timestamp_frame, 480ll);
    CHECK_EQ(stats.latency_ns, 10000000ull);
    sink->close();
    set_master_volume(1.0f);
}

NXTEST(aaudio_pause_preserves_pcm_disconnect_requires_control_thread_recovery) {
    auto sink = make_aaudio_sink();
    sink->set_active(false);
    REQUIRE(sink->open(48000, 6));
    auto* stream = fake_aaudio::stream;
    CHECK_EQ(stream->state, AAUDIO_STREAM_STATE_OPEN);
    int16_t pcm[60]{};
    CHECK_EQ(sink->write(pcm, 10), 0u);
    sink->set_active(true);
    REQUIRE(sink->write(pcm, 10) == 10);
    sink->set_active(false);
    CHECK_EQ(stream->state, AAUDIO_STREAM_STATE_PAUSED);
    CHECK_EQ(sink->queued_frames(), 10u);
    sink->set_active(true);
    CHECK_EQ(sink->queued_frames(), 10u);
    stream->error(stream, stream->error_context, AAUDIO_ERROR_DISCONNECTED);
    CHECK(!sink->available());
    CHECK_EQ(sink->write(pcm, 10), 0u);
    CHECK_EQ(sink->stats().disconnects, 1u);
    sink->set_active(true);
    CHECK(sink->available());
    CHECK_EQ(sink->queued_frames(), 0u);
    fake_aaudio::fail_pause = true;
    sink->set_active(false);
    CHECK(!sink->available());
    CHECK(fake_aaudio::stream == nullptr);
    fake_aaudio::fail_pause = false;
    sink->set_active(true);
    REQUIRE(sink->available());
    fake_aaudio::callback_on_close = true;
    sink.reset(); // callbacks during close still have valid userdata and ring storage
    fake_aaudio::callback_on_close = false;
    CHECK(fake_aaudio::stream == nullptr);
}

NXTEST(pcm_ring_wrap_and_concurrent_producer_preserve_sample_order) {
    PcmRing ring;
    ring.reset(257, 2);
    constexpr uint32_t count = 100000;
    std::thread producer([&] {
        for (uint32_t i = 0; i < count;) {
            const int16_t frame[2] = {static_cast<int16_t>(i % 30000), static_cast<int16_t>(-(static_cast<int>(i % 30000)))};
            if (ring.push(frame, 1, 1.0f)) ++i;
            else std::this_thread::yield();
        }
    });
    bool ordered = true;
    for (uint32_t i = 0; i < count;) {
        int16_t frame[2]{};
        if (ring.pop(frame, 1)) {
            if (frame[0] != static_cast<int16_t>(i % 30000) || frame[1] != -static_cast<int>(i % 30000)) ordered = false;
            ++i;
        } else std::this_thread::yield();
    }
    producer.join();
    CHECK(ordered);
}
