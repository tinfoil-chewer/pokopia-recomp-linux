// SPDX-License-Identifier: GPL-3.0-or-later
#ifdef NXRT_AAUDIO_TEST_BACKEND
#include "tests/fake_aaudio.h"
#else
#include <aaudio/AAudio.h>
#endif
#include <algorithm>
#include <atomic>
#include <ctime>
#include <memory>
#include <mutex>

#include "nxrt/audio_sink.h"
#include "nxrt/log.h"
#include "pcm_ring.h"

namespace nxrt::audio {
namespace {
class AAudioSink final : public AudioSink {
public:
    ~AAudioSink() override { close(); }
    bool open(uint32_t rate, uint32_t channels) override {
        std::lock_guard lock(mu_);
        if (stream_) {
            if (rate != rate_ || channels != channels_) {
                NXLOG_E("audio", "AAudio simultaneous streams with different formats are unsupported");
                return false;
            }
            if (!disconnected_.load(std::memory_order_acquire)) return true;
        }
        close_locked();
        if (rate < 8000 || rate > 192000 || (channels != 2 && channels != 6)) return false;
        rate_ = rate;
        channels_ = channels;
        return open_locked();
    }
    void close() override {
        std::lock_guard lock(mu_);
        close_locked();
    }
    void set_active(bool active) override {
        std::lock_guard lock(mu_);
        active_ = active;
        if (!stream_) {
            if (active && rate_) open_locked();
            return;
        }
        if (!active) {
            const auto result = AAudioStream_requestPause(stream_);
            if (result != AAUDIO_OK) disconnected_.store(true, std::memory_order_release);
            // requestPause is asynchronous. Wait outside the callback, bounded,
            // so return from the lifecycle call means PCM consumption stopped.
            aaudio_stream_state_t state = AAudioStream_getState(stream_);
            for (int attempt = 0; attempt < 8 &&
                 (state == AAUDIO_STREAM_STATE_STARTING || state == AAUDIO_STREAM_STATE_STARTED ||
                  state == AAUDIO_STREAM_STATE_PAUSING); ++attempt) {
                aaudio_stream_state_t next = state;
                if (AAudioStream_waitForStateChange(stream_, state, &next, 20000000) != AAUDIO_OK) break;
                state = next;
            }
            if (state != AAUDIO_STREAM_STATE_PAUSED && state != AAUDIO_STREAM_STATE_OPEN) {
                close_locked();
                disconnected_.store(true, std::memory_order_release);
            }
        } else if (disconnected_.load(std::memory_order_acquire)) {
            close_locked();
            open_locked();
        } else if (AAudioStream_requestStart(stream_) != AAUDIO_OK) {
            disconnected_.store(true, std::memory_order_release);
        }
    }
    uint32_t write(const int16_t* pcm, uint32_t frames) override {
        std::lock_guard lock(mu_);
        written_ += frames;
        if (!pcm || !active_ || !stream_ || disconnected_.load(std::memory_order_acquire)) {
            dropped_ += frames;
            return 0;
        }
        const uint32_t accepted = ring_.push(pcm, frames, effective_volume());
        accepted_ += accepted;
        dropped_ += frames - accepted;
        peak_ = std::max(peak_, ring_.queued());
        return accepted;
    }
    uint32_t queued_frames() override {
        std::lock_guard lock(mu_);
        return queued_locked();
    }
    bool has_device_clock() const override { return true; }
    bool available() const override { return !disconnected_.load(std::memory_order_acquire); }
    uint64_t generation() const override { return generation_.load(std::memory_order_acquire); }
    const char* name() const override { return "aaudio"; }
    SinkStats stats() override {
        std::lock_guard lock(mu_);
        SinkStats s;
        s.frames_written = written_;
        s.frames_accepted = accepted_;
        s.frames_dropped = dropped_;
        s.underruns = underruns_.load(std::memory_order_relaxed);
        s.queued_peak_frames = peak_;
        s.queued_low_frames = low_.load(std::memory_order_relaxed);
        if (s.queued_low_frames == UINT32_MAX) s.queued_low_frames = 0;
        s.sample_rate = negotiated_rate_;
        s.channels = negotiated_channels_;
        s.disconnects = disconnects_.load(std::memory_order_relaxed);
        if (stream_) {
            const int32_t xruns = AAudioStream_getXRunCount(stream_);
            s.device_xruns = xruns < 0 ? 0u : static_cast<uint32_t>(xruns);
            const int64_t read = AAudioStream_getFramesRead(stream_);
            s.device_frames_read = read < 0 ? 0u : static_cast<uint64_t>(read);
            int64_t frame = 0, time = 0;
            if (AAudioStream_getTimestamp(stream_, CLOCK_MONOTONIC, &frame, &time) == AAUDIO_OK) {
                s.timestamp_frame = frame;
                s.timestamp_ns = time;
            }
            if (rate_) s.latency_ns = static_cast<uint64_t>(queued_locked()) * 1000000000ull / rate_;
        }
        return s;
    }
private:
    bool open_locked() {
        AAudioStreamBuilder* builder = nullptr;
        if (AAudio_createStreamBuilder(&builder) != AAUDIO_OK || !builder) return false;
        ring_.reset(rate_ * 120u / 1000u, channels_);
        starved_ = false;
        primed_ = false;
        disconnected_.store(false, std::memory_order_release);
        AAudioStreamBuilder_setDirection(builder, AAUDIO_DIRECTION_OUTPUT);
        AAudioStreamBuilder_setFormat(builder, AAUDIO_FORMAT_PCM_I16);
        AAudioStreamBuilder_setSampleRate(builder, static_cast<int32_t>(rate_));
        AAudioStreamBuilder_setChannelCount(builder, static_cast<int32_t>(channels_));
        AAudioStreamBuilder_setPerformanceMode(builder, AAUDIO_PERFORMANCE_MODE_LOW_LATENCY);
        AAudioStreamBuilder_setSharingMode(builder, AAUDIO_SHARING_MODE_SHARED);
        AAudioStreamBuilder_setDataCallback(builder, data_callback, this);
        AAudioStreamBuilder_setErrorCallback(builder, error_callback, this);
        const auto result = AAudioStreamBuilder_openStream(builder, &stream_);
        AAudioStreamBuilder_delete(builder);
        if (result != AAUDIO_OK || !stream_) {
            NXLOG_E("audio", "AAudio open failed: %d", result);
            close_locked();
            disconnected_.store(true, std::memory_order_release);
            return false;
        }
        if (AAudioStream_getFormat(stream_) != AAUDIO_FORMAT_PCM_I16 ||
            AAudioStream_getSampleRate(stream_) != static_cast<int32_t>(rate_) ||
            AAudioStream_getChannelCount(stream_) != static_cast<int32_t>(channels_)) {
            NXLOG_E("audio", "AAudio negotiated a different PCM format/rate/channel count; conversion is unsupported");
            close_locked();
            disconnected_.store(true, std::memory_order_release);
            return false;
        }
        const int32_t burst = AAudioStream_getFramesPerBurst(stream_);
        negotiated_rate_ = rate_;
        negotiated_channels_ = channels_;
        if (burst > 0 && burst <= INT32_MAX / 2)
            AAudioStream_setBufferSizeInFrames(stream_, burst * 2);
        NXLOG_I("audio", "AAudio PCM16 %u Hz %u channels, burst %d, device buffer %d",
                rate_, channels_, burst, AAudioStream_getBufferSizeInFrames(stream_));
        if (active_ && AAudioStream_requestStart(stream_) != AAUDIO_OK) {
            close_locked();
            disconnected_.store(true, std::memory_order_release);
            return false;
        }
        generation_.fetch_add(1, std::memory_order_release);
        return true;
    }
    void close_locked() {
        if (!stream_) return;
        // No callback takes mu_. AAudio close joins callbacks before we release
        // their storage; only control/producer threads can call this method.
        AAudioStream_requestStop(stream_);
        AAudioStream_close(stream_);
        stream_ = nullptr;
        disconnected_.store(true, std::memory_order_release);
    }
    uint32_t queued_locked() {
        if (!stream_) return 0;
        const int64_t written = AAudioStream_getFramesWritten(stream_);
        const int64_t read = AAudioStream_getFramesRead(stream_);
        const int64_t hardware = std::max<int64_t>(0, written - read);
        const int64_t total = hardware + ring_.queued();
        return static_cast<uint32_t>(std::min<int64_t>(UINT32_MAX, total));
    }
    static aaudio_data_callback_result_t data_callback(AAudioStream*, void* context, void* output, int32_t frames) {
        auto& self = *static_cast<AAudioSink*>(context);
        if (frames <= 0) return AAUDIO_CALLBACK_RESULT_CONTINUE;
        const auto wanted = static_cast<uint32_t>(frames);
        const uint32_t count = self.ring_.pop(static_cast<int16_t*>(output), wanted);
        // read index is owned by this callback; no producer writes the low-water
        // mark. Count one starvation per dry stretch, not one per callback.
        if (count) self.primed_ = true;
        if (self.primed_) {
            if (count < wanted && !self.starved_) self.underruns_.fetch_add(1, std::memory_order_relaxed);
            self.starved_ = count < wanted;
            const uint32_t remaining = self.ring_.queued();
            if (remaining < self.low_.load(std::memory_order_relaxed)) self.low_.store(remaining, std::memory_order_relaxed);
        }
        return AAUDIO_CALLBACK_RESULT_CONTINUE;
    }
    static void error_callback(AAudioStream*, void* context, aaudio_result_t) {
        auto& self = *static_cast<AAudioSink*>(context);
        self.disconnects_.fetch_add(1, std::memory_order_relaxed);
        self.disconnected_.store(true, std::memory_order_release);
    }
    std::mutex mu_;
    AAudioStream* stream_ = nullptr;
    PcmRing ring_;
    uint32_t rate_ = 0, channels_ = 0, peak_ = 0;
    uint32_t negotiated_rate_ = 0, negotiated_channels_ = 0;
    uint64_t written_ = 0, accepted_ = 0, dropped_ = 0;
    bool active_ = true, starved_ = false, primed_ = false;
    std::atomic<bool> disconnected_{true};
    std::atomic<uint64_t> underruns_{0};
    std::atomic<uint64_t> generation_{0};
    std::atomic<uint32_t> disconnects_{0}, low_{UINT32_MAX};
};
} // namespace
std::shared_ptr<AudioSink> make_aaudio_sink() { return std::make_shared<AAudioSink>(); }
} // namespace nxrt::audio
