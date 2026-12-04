// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include <algorithm>
#include <atomic>
#include <cstdint>
#include <cstring>
#include <vector>

namespace nxrt::audio {

// One serialized producer and one AAudio callback consumer. Reset only after
// closing the stream, when neither side can touch storage. No callback locks.
class PcmRing {
public:
    void reset(uint32_t capacity, uint32_t channels) {
        samples_.assign(static_cast<size_t>(capacity) * channels, 0);
        capacity_ = capacity;
        channels_ = channels;
        read_.store(0);
        write_.store(0);
    }
    uint32_t push(const int16_t* pcm, uint32_t frames, float volume) {
        const uint64_t write = write_.load(std::memory_order_relaxed);
        const uint64_t read = read_.load(std::memory_order_acquire);
        const uint32_t count = std::min(frames, capacity_ - static_cast<uint32_t>(write - read));
        for (uint32_t i = 0; i < count; ++i) {
            int16_t* dst = samples_.data() + ((write + i) % capacity_) * channels_;
            const int16_t* src = pcm + static_cast<size_t>(i) * channels_;
            for (uint32_t c = 0; c < channels_; ++c) dst[c] = static_cast<int16_t>(src[c] * volume);
        }
        write_.store(write + count, std::memory_order_release);
        return count;
    }
    uint32_t pop(int16_t* output, uint32_t frames) {
        const uint64_t read = read_.load(std::memory_order_relaxed);
        const uint64_t write = write_.load(std::memory_order_acquire);
        const uint32_t count = static_cast<uint32_t>(std::min<uint64_t>(frames, write - read));
        for (uint32_t i = 0; i < count; ++i)
            std::memcpy(output + static_cast<size_t>(i) * channels_,
                        samples_.data() + ((read + i) % capacity_) * channels_, channels_ * sizeof(int16_t));
        read_.store(read + count, std::memory_order_release);
        std::fill(output + static_cast<size_t>(count) * channels_, output + static_cast<size_t>(frames) * channels_, int16_t{0});
        return count;
    }
    // Called by the serialized control/producer side; the consumer may advance
    // read, but write cannot change under us.
    uint32_t queued() const {
        const uint64_t write = write_.load(std::memory_order_acquire);
        const uint64_t read = read_.load(std::memory_order_acquire);
        return static_cast<uint32_t>(write - read);
    }
private:
    static_assert(std::atomic<uint64_t>::is_always_lock_free);
    std::vector<int16_t> samples_;
    uint32_t capacity_ = 0, channels_ = 0;
    alignas(64) std::atomic<uint64_t> read_{0};
    alignas(64) std::atomic<uint64_t> write_{0};
};
} // namespace nxrt::audio
