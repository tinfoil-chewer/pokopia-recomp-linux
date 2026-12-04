// SPDX-License-Identifier: GPL-3.0-or-later
#include "lifted_ipc.h"
#include "nxrt/memory.h"
#include "nxrt/module.h"
#include "guest_image.h"
#include <cstdio>
#include <cstring>
#include <vector>
#include <sys/mman.h>

int main(int argc, char** argv) {
    if (argc != 2 || !*argv[1]) {
        std::fprintf(stderr, "usage: pokopia_lifted_probe <persistent-error-context-directory>\n");
        return 1;
    }
    std::string report;
    std::string error;
    if (nxrt::module_load_nso_memory(guest_image, sizeof guest_image - 1, {"truncated"}, &error)) {
        std::fprintf(stderr, "truncated NSO unexpectedly loaded\n");
        return 1;
    }
    std::vector<unsigned char> corrupt(guest_image, guest_image + sizeof guest_image);
    uint32_t compressed_text;
    std::memcpy(&compressed_text, corrupt.data() + 0x10, sizeof compressed_text);
    corrupt[compressed_text] = corrupt[compressed_text + 1] = corrupt[compressed_text + 2] = 0;
    if (nxrt::module_load_nso_memory(corrupt.data(), corrupt.size(), {"corrupt-lz4"}, &error)) {
        std::fprintf(stderr, "corrupt LZ4 NSO unexpectedly loaded\n");
        return 1;
    }
    for (int i = 0; i < 2; ++i) {
        const bool ok = run_lifted_ipc(report);
        std::fprintf(ok ? stdout : stderr, "%s\n", report.c_str());
        if (!ok) return 1;
    }
    if (!run_lifted_ipc(report, true, true, argv[1])) {
        std::fprintf(stderr, "%s\n", report.c_str());
        return 1;
    }
    std::fprintf(stdout, "%s\n", report.c_str());
    void* requested = reinterpret_cast<void*>(nxrt::mem::kHeapBase);
    void* blocker = mmap(requested, nxrt::mem::kAllocGranularity, PROT_READ | PROT_WRITE,
                         MAP_PRIVATE | MAP_ANONYMOUS | 0x100000, -1, 0);
    if (blocker == MAP_FAILED) { std::perror("foreign old-heap fixture"); return 1; }
    if (blocker != requested) {
        std::fprintf(stderr, "kernel ignored non-replacing exact mapping\n");
        munmap(blocker, nxrt::mem::kAllocGranularity);
        return 1;
    }
    *static_cast<volatile uint64_t*>(blocker) = 0x13579;
    const bool ok = run_lifted_ipc(report);
    const bool preserved = *static_cast<volatile uint64_t*>(blocker) == 0x13579;
    const int released = munmap(blocker, nxrt::mem::kAllocGranularity);
    std::fprintf(ok ? stdout : stderr, "%s\n", report.c_str());
    if (!preserved) std::fprintf(stderr, "foreign old-heap mapping changed\n");
    if (released) std::perror("release foreign old-heap fixture");
    return ok && preserved && released == 0 ? 0 : 1;
}
