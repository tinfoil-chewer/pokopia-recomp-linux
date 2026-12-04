// SPDX-License-Identifier: GPL-3.0-or-later
#include "nxrt/memory_telemetry.h"
#include <charconv>
#include <fstream>
#include <limits>
#include <sstream>

namespace nxrt::telemetry {
namespace {
constexpr size_t max_proc_bytes = 64 * 1024;
std::string_view trim(std::string_view s) {
    while (!s.empty() && (s.front() == ' ' || s.front() == '\t')) s.remove_prefix(1);
    while (!s.empty() && (s.back() == ' ' || s.back() == '\t' || s.back() == '\r')) s.remove_suffix(1);
    return s;
}
std::optional<uint64_t> field(std::string_view text, std::string_view key) {
    if (text.size() > max_proc_bytes) return {};
    bool seen = false;
    std::optional<uint64_t> result;
    while (!text.empty()) {
        const auto end = text.find('\n');
        auto line = text.substr(0, end);
        text = end == text.npos ? std::string_view{} : text.substr(end + 1);
        const auto colon = line.find(':');
        if (colon == line.npos || line.substr(0, colon) != key) continue;
        if (seen) return {};
        seen = true;
        line = trim(line.substr(colon + 1));
        uint64_t kb = 0;
        const auto [p, ec] = std::from_chars(line.data(), line.data() + line.size(), kb);
        if (ec != std::errc{} || p == line.data() + line.size() || (*p != ' ' && *p != '\t') ||
            trim(std::string_view(p, line.data() + line.size() - p)) != "kB" ||
            kb > std::numeric_limits<uint64_t>::max() / 1024) return {};
        result = kb * 1024;
    }
    return result;
}
std::string read_proc(const char* path) {
    std::ifstream file(path, std::ios::binary);
    if (!file) return {};
    std::string data(max_proc_bytes + 1, '\0');
    file.read(data.data(), data.size());
    if (file.bad() || file.gcount() > static_cast<std::streamsize>(max_proc_bytes)) return {};
    data.resize(static_cast<size_t>(file.gcount()));
    return data;
}
std::string label(std::string_view text) {
    std::string out;
    for (char c : text.substr(0, 64))
        out += ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
                (c >= '0' && c <= '9') || c == '.' || c == '_' || c == '-') ? c : '_';
    return out;
}
std::string value(std::optional<uint64_t> bytes) {
    return bytes ? std::to_string(*bytes) : "unavailable";
}
}
ProcessMemory parse_process_memory(std::string_view status, std::string_view rollup) {
    ProcessMemory out;
    out.status_readable = !status.empty() && status.size() <= max_proc_bytes;
    out.rollup_readable = !rollup.empty() && rollup.size() <= max_proc_bytes;
    out.rss_bytes = field(status, "VmRSS");
    if (!out.rss_bytes) {
        out.rss_bytes = field(rollup, "Rss");
        out.rss_from_rollup = out.rss_bytes.has_value();
    }
    out.pss_bytes = field(rollup, "Pss");
    return out;
}
ProcessMemory sample_process_memory() {
    return parse_process_memory(read_proc("/proc/self/status"), read_proc("/proc/self/smaps_rollup"));
}
MemorySnapshot MemorySampler::sample(std::string_view milestone, gfx::Device* device,
        std::optional<gfx::DecodedTextureMemory> decoded, bool force) {
    std::lock_guard lock(mutex_);
    const auto now = std::chrono::steady_clock::now();
    if (!force && last_ && now - sampled_at_ < std::chrono::seconds(1)) {
        auto result = *last_;
        result.cached = true;
        return result;
    }
    MemorySnapshot out;
    out.milestone = label(milestone);
    out.monotonic_ns = std::chrono::duration_cast<std::chrono::nanoseconds>(now.time_since_epoch()).count();
    out.process = sample_process_memory();
    if (device) out.gpu = device->memory_stats();
    out.decoded = decoded;
    sampled_at_ = now;
    last_ = out;
    return out;
}
std::string format_memory_snapshot(const MemorySnapshot& s) {
    std::ostringstream out;
    out << "memory milestone=" << label(s.milestone) << " monotonic_ns=" << s.monotonic_ns
        << " cached=" << s.cached << " units=bytes rss=" << value(s.process.rss_bytes)
        << " proc_self_status=" << (s.process.status_readable ? "readable" : "unavailable")
        << " proc_self_smaps_rollup=" << (s.process.rollup_readable ? "readable" : "unavailable")
        << " rss_source=" << (!s.process.rss_bytes ? "unavailable" :
            s.process.rss_from_rollup ? "proc_self_smaps_rollup" : "proc_self_status")
        << " pss=" << value(s.process.pss_bytes)
        << " pss_source=" << (s.process.pss_bytes ? "proc_self_smaps_rollup" : "unavailable")
        << " gpu_cpu_overlap=possible_do_not_add";
    if (!s.gpu || !s.gpu->available) out << " gpu=unavailable";
    else {
        const auto& g = *s.gpu;
        out << " vma_allocations=" << g.allocations << " vma_allocation_bytes=" << g.bytes
            << " vma_blocks=" << g.blocks << " vma_block_bytes=" << g.block_bytes
            << " memory_budget_extension=" << g.memory_budget_enabled;
        for (const auto& h : g.heaps) {
            out << " heap[" << h.index << "]={device_local:" << h.device_local
                << ",host_visible:" << h.host_visible << ",size:" << h.size
                << ",vma_allocation_bytes:" << h.allocation_bytes << ",vma_block_bytes:" << h.block_bytes
                << ",vma_estimated_usage:" << h.estimated_usage << ",vma_estimated_budget:" << h.estimated_budget
                << ",driver_usage:" << value(h.driver_available ? std::optional{h.driver_usage} : std::nullopt)
                << ",driver_budget:" << value(h.driver_available ? std::optional{h.driver_budget} : std::nullopt) << '}';
        }
    }
    if (!s.decoded || !s.decoded->available) out << " decoded=unavailable";
    else {
        const auto& d = *s.decoded;
        out << " decoded_accounting=logical_estimate_not_allocation"
            << " decoded_logical_images=" << d.images << " decoded_source_logical_bytes=" << d.source_bytes
            << " decoded_output_logical_bytes=" << d.output_bytes
            << " decoded_output_high_water=" << d.output_high_water
            << " cpu_decode_working_output_bytes=" << d.cpu_working_bytes
            << " cpu_decode_working_output_high_water=" << d.cpu_working_high_water
            << " cpu_decode_output_allocated_cumulative=" << d.cpu_output_cumulative;
        if (d.source_bytes) out << " decoded_amplification=" << static_cast<double>(d.output_bytes) / d.source_bytes;
        else out << " decoded_amplification=unavailable";
    }
    return out.str();
}
} // namespace nxrt::telemetry
