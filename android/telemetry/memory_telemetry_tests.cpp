// SPDX-License-Identifier: GPL-3.0-or-later
#include "nxrt/memory_telemetry.h"
#include "nvn_texture_memory.h"
#include <cstdio>
#include <cstdlib>
#include <thread>

#define CHECK(condition) do { if (!(condition)) { \
    std::fprintf(stderr, "FAIL line %d: %s\n", __LINE__, #condition); return 1; } } while (0)

int main() {
    using namespace nxrt::telemetry;
    namespace memory = nxrt::nvn::be::texture_memory;
    auto parsed = parse_process_memory("Name:\towned\nVmRSS:\t123 kB\n", "Rss: 124 kB\nPss: 77 kB\n");
    CHECK(parsed.rss_bytes == 123 * 1024 && parsed.pss_bytes == 77 * 1024 && !parsed.rss_from_rollup);
    parsed = parse_process_memory("", "Rss: 4 kB\nPss: 0 kB\n");
    CHECK(parsed.rss_bytes == 4096 && parsed.pss_bytes == 0 && parsed.rss_from_rollup);
    for (const char* bad : {"", "4", "-1 kB", "+1 kB", "4 KB", "4 MB", "4kB", "4 kB extra",
            "18446744073709551616 kB", "18014398509481984 kB", "garbage kB"}) {
        parsed = parse_process_memory(std::string("VmRSS: ") + bad + "\n", std::string("Pss: ") + bad + "\n");
        CHECK(!parsed.rss_bytes && !parsed.pss_bytes);
    }
    CHECK(!parse_process_memory("VmRSS: 4 kB\nVmRSS: 5 kB\n", "Pss_Anon: 9 kB\n").rss_bytes);
    CHECK(!parse_process_memory("", "Pss: 1 kB\nPss: 1 kB\n").pss_bytes);
    CHECK(!parse_process_memory("", "Rss: 1 kB\nPss_Anon: 1 kB\n").pss_bytes);
    CHECK(!parse_process_memory(std::string(65537, 'x'), "").status_readable);
    CHECK(!parse_process_memory("", "").rss_bytes);
    CHECK(memory::logical_bytes(5, 7, 1, 3, 1, 4, 4, 16) == 96);
    CHECK(memory::logical_bytes(5, 7, 1, 3, 1, 1, 1, 4) == 168);
    CHECK(!memory::logical_bytes(UINT32_MAX, UINT32_MAX, UINT32_MAX, 32, UINT32_MAX, 1, 1, 16));
    CHECK(!memory::logical_bytes(1, 1, 1, 33, 1, 1, 1, 4));
    CHECK(!memory::logical_bytes(1, 1, 1, 1, 1, 0, 1, 4));
    memory::image_add(96, 168);
    CHECK(memory::snapshot().source_bytes == 96 && memory::snapshot().output_bytes == 168);
    {
        memory::CpuWorkingOutput a(168);
        std::thread worker([] { memory::CpuWorkingOutput b(336); });
        worker.join();
        CHECK(memory::snapshot().cpu_working_bytes == 168);
    }
    memory::image_remove(96, 168);
    const auto counted = memory::snapshot();
    CHECK(counted.available && !counted.images && !counted.output_bytes && !counted.source_bytes);
    CHECK(counted.output_high_water == 168 && counted.cpu_working_high_water == 504);
    CHECK(!counted.cpu_working_bytes && counted.cpu_output_cumulative == 504);

    MemorySnapshot missing;
    const auto unavailable = format_memory_snapshot(missing);
    CHECK(unavailable.find("pss=unavailable") != unavailable.npos);
    CHECK(unavailable.find("gpu=unavailable") != unavailable.npos);
    missing.gpu.emplace();
    missing.gpu->available = true;
    nxrt::gfx::Device::HeapMemoryStats heap;
    heap.estimated_budget = 800;
    heap.size = 1000;
    heap.driver_available = true;
    heap.driver_usage = 1200;
    heap.driver_budget = 1100;
    missing.gpu->heaps.push_back(heap);
    const auto raw = format_memory_snapshot(missing);
    CHECK(raw.find("driver_budget:1100") != raw.npos && raw.find("driver_usage:1200") != raw.npos);
    CHECK(raw.find("vma_estimated_budget:800") != raw.npos);
    missing.gpu->heaps[0].driver_available = false;
    const auto estimate_only = format_memory_snapshot(missing);
    CHECK(estimate_only.find("driver_budget:unavailable") != estimate_only.npos &&
          estimate_only.find("driver_usage:unavailable") != estimate_only.npos &&
          estimate_only.find("vma_estimated_budget:800") != estimate_only.npos);
    MemorySampler sampler;
    auto live = sampler.sample("owned-process", nullptr, {}, true);
    CHECK(live.process.rss_bytes && *live.process.rss_bytes > 0);
    // On restricted hosts missing PSS is allowed, but must remain unavailable.
    CHECK(live.process.pss_bytes || format_memory_snapshot(live).find("pss=unavailable") != std::string::npos);
    std::puts(format_memory_snapshot(live).c_str());
    const auto cached = sampler.sample("not-collected");
    CHECK(cached.cached && cached.monotonic_ns == live.monotonic_ns && cached.milestone == live.milestone);
    const auto explicit_sample = sampler.sample("explicit-milestone", nullptr, {}, true);
    CHECK(!explicit_sample.cached && explicit_sample.milestone == "explicit-milestone");
    std::puts("PASS: strict proc parsing, unavailable provenance, bounded self sample, checked texture accounting");
}
