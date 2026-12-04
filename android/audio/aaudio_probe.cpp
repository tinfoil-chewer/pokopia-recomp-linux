// SPDX-License-Identifier: GPL-3.0-or-later
#if !defined(__ANDROID__) || defined(NXRT_AAUDIO_TEST_BACKEND)
#error "This probe requires Android and the real AAudio backend"
#endif
#include "nxrt/audio_sink.h"

#include <array>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <thread>

namespace {
using Clock = std::chrono::steady_clock;
using namespace std::chrono_literals;
constexpr uint32_t kRate = 48000, kChannels = 2, kFrames = kRate / 10;

class Deadline {
public:
    Deadline() : worker_([this] {
        std::unique_lock lock(mu_);
        if (!cv_.wait_for(lock, 6s, [this] { return done_; })) {
            std::fprintf(stderr, "FAIL: six-second watchdog expired; normal AAudio teardown could not be verified\n");
            std::fflush(stderr);
            std::_Exit(124);
        }
    }) {}
    ~Deadline() {
        {
            std::lock_guard lock(mu_);
            done_ = true;
        }
        cv_.notify_one();
        worker_.join();
    }
private:
    std::mutex mu_;
    std::condition_variable cv_;
    bool done_ = false;
    std::thread worker_;
};

struct AudioCleanup {
    ~AudioCleanup() { nxrt::audio::shutdown(); }
};

bool fail(const char* message) {
    std::fprintf(stderr, "FAIL: %s\n", message);
    return false;
}

void report(const char* phase, const std::shared_ptr<nxrt::audio::AudioSink>& sink) {
    std::printf("%s: %s; queue=%u frames; generation=%llu; available=%d; host_active=%d\n",
                phase, nxrt::audio::format_stats(sink->name(), sink->stats()).c_str(), sink->queued_frames(),
                static_cast<unsigned long long>(sink->generation()), sink->available(), nxrt::audio::host_active());
}

bool healthy(const std::shared_ptr<nxrt::audio::AudioSink>& sink, uint64_t generation) {
    return sink->available() && sink->generation() == generation && sink->stats().disconnects == 0;
}

bool run_interval(const char* phase, const std::shared_ptr<nxrt::audio::AudioSink>& sink,
                  const std::array<int16_t, kFrames * kChannels>& pcm, uint64_t generation) {
    const auto before = sink->stats();
    if (sink->write(pcm.data(), kFrames) != kFrames) return fail("finite PCM interval was not fully accepted");
    const auto deadline = Clock::now() + 2s;
    while (Clock::now() < deadline) {
        if (!healthy(sink, generation)) return fail("AAudio disconnected or recreated its stream");
        const auto now = sink->stats();
        if (now.device_frames_read < before.device_frames_read) return fail("device frame counter regressed");
        // Only the production data callback can prime and then starve this
        // finite ring. A device counter alone could also advance over silence.
        if (now.underruns > before.underruns && now.device_frames_read - before.device_frames_read >= kFrames) {
            report(phase, sink);
            const bool timestamp_progress = before.timestamp_frame >= 0 && before.timestamp_ns > 0 &&
                now.timestamp_frame > before.timestamp_frame && now.timestamp_ns > before.timestamp_ns;
            std::printf("%s: callback_consumption=observed; device_read_delta=%llu; "
                        "timestamp_available=%d; timestamp_progress=%d\n", phase,
                        static_cast<unsigned long long>(now.device_frames_read - before.device_frames_read),
                        now.timestamp_frame >= 0 && now.timestamp_ns > 0, timestamp_progress);
            return true;
        }
        std::this_thread::sleep_for(5ms);
    }
    report(phase, sink);
    return fail("timed out waiting for callback ring consumption and consumed device-clock progress");
}

bool probe() {
    using namespace nxrt::audio;
    // Override only this process: no config files, WAVs, periodic logger, or
    // inherited null/paced selection. Muting still exercises real PCM consumption.
    if (setenv("NXRT_AUDIO_SINK", "auto", 1) != 0 ||
        setenv("NXRT_AUDIO_WAV_DUMP", "", 1) != 0 ||
        setenv("NXRT_AUDIO_STATS_INTERVAL", "0", 1) != 0 ||
        setenv("NXRT_AUDIO_VOLUME", "1", 1) != 0) return fail("could not configure the probe process");
    set_host_active(false);
    AudioCleanup cleanup;
    set_master_volume(1.0f);
    set_muted(true);
    auto output = sink();
    if (std::strcmp(output->name(), "aaudio") != 0 || !output->has_device_clock())
        return fail("production auto selection did not choose the AAudio device-clock sink");
    std::printf("requested: production auto -> %s, PCM16 %u Hz/%u channels; "
                "two 100-ms synthetic intervals; muted to digital silence\n", output->name(), kRate, kChannels);
    if (!output->open(kRate, kChannels)) return fail("real AAudio stream open failed; no fallback allowed");
    const uint64_t generation = output->generation();
    const auto opened = output->stats();
    if (!generation || !healthy(output, generation) || opened.sample_rate != kRate || opened.channels != kChannels)
        return fail("AAudio did not report the exact requested PCM16 format/rate/channels");
    report("opened-inactive", output);
    std::array<int16_t, kFrames * kChannels> pcm{};
    for (uint32_t frame = 0; frame < kFrames; ++frame) {
        const auto sample = static_cast<int16_t>((static_cast<int>(frame % 96) - 48) * 32);
        pcm[frame * kChannels] = sample;
        pcm[frame * kChannels + 1] = static_cast<int16_t>(-sample);
    }
    set_host_active(true);
    if (!host_active() || !run_interval("active", output, pcm, generation)) return false;

    set_host_active(false);
    if (host_active() || !healthy(output, generation)) return fail("pause closed or lost the stream");
    // Allow already submitted platform audio to settle before the stable window.
    std::this_thread::sleep_for(100ms);
    const auto paused = output->stats();
    constexpr uint32_t paused_attempt = 240;
    if (output->write(pcm.data(), paused_attempt) != 0) return fail("inactive sink accepted PCM");
    std::this_thread::sleep_for(150ms);
    const auto held = output->stats();
    if (!healthy(output, generation) || held.device_frames_read != paused.device_frames_read ||
        held.frames_accepted != paused.frames_accepted || held.underruns != paused.underruns)
        return fail("consumption or callback starvation advanced during the paused observation window");
    report("paused", output);
    std::printf("paused: 150-ms stable window; %u deliberately rejected frames are included in dropped count\n", paused_attempt);

    set_host_active(true);
    if (!host_active() || !run_interval("resumed", output, pcm, generation)) return false;
    const auto final = output->stats();
    if (final.frames_accepted != 2 * kFrames || final.frames_dropped != paused_attempt)
        return fail("unexpected accepted/dropped frame accounting");
    report("before-shutdown", output);
    const auto closing = Clock::now();
    shutdown();
    if (host_active() || output->available() || output->queued_frames() != 0)
        return fail("shutdown did not deactivate and close AAudio");
    std::printf("PASS: real AAudio open/callback/device-clock/pause/resume/shutdown observed; "
                "shutdown_ms=%lld; no audible-output, physical-hardware, or guest-IPC claim\n",
                static_cast<long long>(std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - closing).count()));
    return true;
}
} // namespace

int main() {
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    Deadline deadline;
    return probe() ? EXIT_SUCCESS : EXIT_FAILURE;
}
