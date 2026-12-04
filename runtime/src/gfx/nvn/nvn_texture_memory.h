// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include "nxrt/gfx.h"
#include <algorithm>
#include <limits>
#include <optional>

namespace nxrt::nvn::be::texture_memory {
inline std::mutex mutex;
inline gfx::DecodedTextureMemory totals;

inline std::optional<uint64_t> logical_bytes(uint32_t w, uint32_t h, uint32_t d,
        uint32_t levels, uint32_t layers, uint32_t bw, uint32_t bh, uint32_t bytes) {
    if (!w || !h || !d || !levels || levels > 32 || !layers || !bw || !bh || !bytes) return {};
    uint64_t total = 0;
    for (uint32_t mip = 0; mip < levels; ++mip) {
        uint64_t size = (uint64_t{w} + bw - 1) / bw;
        for (uint64_t factor : {(uint64_t{h} + bh - 1) / bh, uint64_t{d}, uint64_t{layers}, uint64_t{bytes}}) {
            if (size > std::numeric_limits<uint64_t>::max() / factor) return {};
            size *= factor;
        }
        if (size > std::numeric_limits<uint64_t>::max() - total) return {};
        total += size;
        w = std::max(1u, w / 2); h = std::max(1u, h / 2); d = std::max(1u, d / 2);
    }
    return total;
}
inline void add(uint64_t& to, uint64_t bytes) {
    if (bytes > std::numeric_limits<uint64_t>::max() - to) totals.available = false;
    else to += bytes;
}
inline void remove(uint64_t& from, uint64_t bytes) {
    if (bytes > from) totals.available = false;
    else from -= bytes;
}
inline gfx::DecodedTextureMemory snapshot() {
    std::lock_guard lock(mutex);
    return totals;
}
inline void image_add(uint64_t source, uint64_t output) {
    std::lock_guard lock(mutex);
    add(totals.images, 1);
    add(totals.source_bytes, source);
    add(totals.output_bytes, output);
    totals.output_high_water = std::max(totals.output_high_water, totals.output_bytes);
}
inline void image_remove(uint64_t source, uint64_t output) {
    std::lock_guard lock(mutex);
    remove(totals.images, 1);
    remove(totals.source_bytes, source);
    remove(totals.output_bytes, output);
}
class CpuWorkingOutput {
    uint64_t bytes_;
public:
    explicit CpuWorkingOutput(uint64_t bytes) : bytes_(bytes) {
        std::lock_guard lock(mutex);
        add(totals.cpu_working_bytes, bytes_);
        add(totals.cpu_output_cumulative, bytes_);
        totals.cpu_working_high_water = std::max(totals.cpu_working_high_water, totals.cpu_working_bytes);
    }
    ~CpuWorkingOutput() {
        std::lock_guard lock(mutex);
        remove(totals.cpu_working_bytes, bytes_);
    }
    CpuWorkingOutput(const CpuWorkingOutput&) = delete;
    CpuWorkingOutput& operator=(const CpuWorkingOutput&) = delete;
};
} // namespace nxrt::nvn::be::texture_memory
