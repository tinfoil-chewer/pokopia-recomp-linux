// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include "nxrt/gfx.h"
#include <chrono>
#include <optional>
#include <string_view>

namespace nxrt::telemetry {
struct ProcessMemory {
    std::optional<uint64_t> rss_bytes, pss_bytes;
    bool status_readable = false, rollup_readable = false;
    bool rss_from_rollup = false;
};
// Strict kB fields only, overflow/malformed/duplicate fields are unavailable.
// Empty strings mean unavailable input. Inputs are bounded to 64 KiB each.
ProcessMemory parse_process_memory(std::string_view status, std::string_view smaps_rollup);
ProcessMemory sample_process_memory(); // /proc/self only; never other processes

struct MemorySnapshot {
    std::string milestone;
    uint64_t monotonic_ns = 0;
    bool cached = false;
    ProcessMemory process;
    std::optional<gfx::Device::MemoryStats> gpu;
    std::optional<gfx::DecodedTextureMemory> decoded;
};
class MemorySampler {
public:
    // At most once/second normally. force=true is for explicit startup/first-frame
    // milestones, not a frame loop. No watcher. Device is borrowed only during
    // this call; caller must synchronize its lifetime with sampling.
    MemorySnapshot sample(std::string_view milestone, gfx::Device* device = nullptr,
        std::optional<gfx::DecodedTextureMemory> decoded = {}, bool force = false);
private:
    std::mutex mutex_;
    std::optional<MemorySnapshot> last_;
    std::chrono::steady_clock::time_point sampled_at_{};
};
// Bytes, provenance, unavailable values, and UMA overlap warning; never a RAM sum.
std::string format_memory_snapshot(const MemorySnapshot& snapshot);
} // namespace nxrt::telemetry
