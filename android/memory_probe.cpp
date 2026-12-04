// SPDX-License-Identifier: GPL-3.0-or-later
#include "nxrt/memory.h"
#include "../runtime/src/mem/posix_span.h"

#include <csignal>
#include <array>
#include <cerrno>
#include <cstdio>
#include <limits>
#include <sys/mman.h>
#include <sys/wait.h>
#include <unistd.h>

#if defined(NXRT_TEST_MMAP_WRAP)
enum class MapFault { None, RefuseShared, OccupyShared };
MapFault map_fault = MapFault::None;
uint64_t fault_address = 0;
void* foreign_mapping = nullptr;
extern "C" void* __real_mmap(void*, size_t, int, int, int, off_t);
extern "C" void* __wrap_mmap(void* at, size_t size, int prot, int flags, int fd, off_t offset) {
    if (map_fault != MapFault::None && reinterpret_cast<uintptr_t>(at) == fault_address &&
        fd >= 0 && (flags & MAP_SHARED)) {
        const auto fault = map_fault;
        map_fault = MapFault::None;
        if (fault == MapFault::OccupyShared)
            foreign_mapping = __real_mmap(at, size, PROT_READ | PROT_WRITE,
                MAP_PRIVATE | MAP_ANONYMOUS | 0x100000, -1, 0);
        errno = fault == MapFault::OccupyShared ? EEXIST : ENOMEM;
        return MAP_FAILED;
    }
    return __real_mmap(at, size, prot, flags, fd, offset);
}
#endif

namespace {
namespace mem = nxrt::mem;
constexpr uint64_t kGr = mem::kAllocGranularity;
uint64_t host_page;

#define REQUIRE(expression) do { if (!(expression)) { \
    std::fprintf(stderr, "FAIL line %d: %s\n", __LINE__, #expression); return false; \
} } while (false)

volatile uint8_t& byte(uint64_t a) { return *reinterpret_cast<volatile uint8_t*>(a); }

bool access_faults(uint64_t addr, bool write) {
    const pid_t child = fork();
    if (child < 0) { std::perror("fork"); return false; }
    if (!child) {
        struct sigaction action{};
        action.sa_handler = [](int signal) { _exit(128 + signal); };
        sigemptyset(&action.sa_mask);
        if (sigaction(SIGSEGV, &action, nullptr) || sigaction(SIGBUS, &action, nullptr)) _exit(1);
        if (write) byte(addr) = 0x55;
        else { const uint8_t value = byte(addr); (void)value; }
        _exit(0);
    }
    int status = 0;
    if (waitpid(child, &status, 0) != child) { std::perror("waitpid"); return false; }
    return WIFEXITED(status) && (WEXITSTATUS(status) == 128 + SIGSEGV || WEXITSTATUS(status) == 128 + SIGBUS);
}

bool fixed_mappings() {
    const uint64_t a = mem::kMainBase;
    REQUIRE(mem::init({4 * kGr, false}));
    REQUIRE(mem::reserve_fixed(a, 4 * kGr, "synthetic image"));
    REQUIRE(!mem::is_mapped(a, 1));
    REQUIRE(!mem::protect(a, host_page, mem::Prot::R));
    REQUIRE(mem::commit(a + 1, 2 * host_page - 1));
    byte(a) = 0x31;
    byte(a + host_page) = 0x72;
    REQUIRE(mem::is_mapped(a + 1, host_page));
    REQUIRE(!mem::is_mapped(a, 3 * host_page));
    REQUIRE(!mem::reserve_fixed(a, 4 * kGr, "duplicate"));
    REQUIRE(!mem::reserve_fixed(a + kGr, 4 * kGr, "overlap"));
    REQUIRE(byte(a) == 0x31 && byte(a + host_page) == 0x72);
    REQUIRE(mem::protect(a, host_page, mem::Prot::R));
    REQUIRE(byte(a) == 0x31 && access_faults(a, true));
    REQUIRE(mem::protect(a, host_page, mem::Prot::None));
    REQUIRE(!mem::is_mapped(a, 1) && access_faults(a, false));
    REQUIRE(mem::commit(a, host_page));
    REQUIRE(byte(a) == 0x31);
    REQUIRE(!mem::protect(a, 3 * host_page, mem::Prot::R));
    byte(a) = 0x32;  // failed multi-page protect must not leave the committed prefix read-only
    REQUIRE(mem::decommit(a, host_page));
    REQUIRE(access_faults(a, false) && !mem::is_mapped(a, 1));
    REQUIRE(byte(a + host_page) == 0x72);
    REQUIRE(!mem::protect(a, host_page, mem::Prot::RW));
    REQUIRE(mem::commit(a, host_page));
    REQUIRE(byte(a) == 0);  // anonymous decommit discards contents
    REQUIRE(mem::commit(a + 2 * host_page, host_page, mem::Prot::None));
    REQUIRE(!mem::is_mapped(a + 2 * host_page, 1));
    REQUIRE(mem::protect(a + 2 * host_page, host_page, mem::Prot::RW));
    byte(a + 2 * host_page) = 0x43;

    if (host_page > mem::kPage) {
        REQUIRE(!mem::protect(a, mem::kPage, mem::Prot::R));
        REQUIRE(!mem::decommit(a + mem::kPage, mem::kPage));
        REQUIRE(!mem::commit(a + mem::kPage, mem::kPage, mem::Prot::None));
        byte(a + mem::kPage) = 0x24;  // rejected operations must not affect neighboring guest pages
    }
    REQUIRE(!mem::reserve_fixed(a + 1, kGr, "bad alignment"));
    REQUIRE(!mem::reserve_fixed(0, kGr, "null"));
    REQUIRE(!mem::reserve_fixed(a + 8 * kGr, 0, "empty"));
    REQUIRE(!mem::commit(std::numeric_limits<uint64_t>::max() - 3, 8));
    REQUIRE(!mem::protect(a + 8 * kGr, host_page, mem::Prot::RW));
    REQUIRE(mem::commit(a, 0) && mem::decommit(a, 0) && mem::protect(a, 0, mem::Prot::None));
    REQUIRE(mem::release_fixed(a));
    REQUIRE(!mem::release_fixed(a));
    REQUIRE(mem::reserve_fixed(a, kGr, "released range"));
    return true;
}

bool external_collision() {
    const uint64_t a = mem::kMainBase + 0x1000000;
    void* external = mmap(reinterpret_cast<void*>(a), kGr, PROT_READ | PROT_WRITE,
                          MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    REQUIRE(external != MAP_FAILED);
    if (reinterpret_cast<uintptr_t>(external) != a) {
        munmap(external, kGr);
        REQUIRE(false);
    }
    byte(a) = 0x61;
    const bool refused = !mem::reserve_fixed(a, kGr, "foreign mapping");
    const bool mutations_refused = !mem::commit(a, host_page) &&
        !mem::protect(a, host_page, mem::Prot::None) && !mem::decommit(a, host_page);
    const bool preserved = byte(a) == 0x61;
    REQUIRE(munmap(external, kGr) == 0);
    REQUIRE(refused && mutations_refused && preserved);
    REQUIRE(mem::reserve_fixed(a, kGr, "foreign mapping removed"));
    return true;
}

bool heap_aliases() {
    REQUIRE(mem::init({4 * kGr, false}));
    REQUIRE(!mem::heap_create(mem::kHeapMax + 1));
    REQUIRE(mem::heap_create(3 * kGr + 1));
    REQUIRE(mem::heap_reserved() == 4 * kGr && mem::heap_committed() == 0);
    REQUIRE(mem::heap_create(kGr) && mem::heap_reserved() == 4 * kGr);
    const uint64_t alias = mem::heap_alias(kGr, kGr);
    REQUIRE(alias >= mem::layout().alias_base && alias < mem::layout().alias_base + mem::kAliasSize);
    REQUIRE(!mem::is_mapped(alias, 1) && access_faults(alias, false));
    REQUIRE(mem::heap_commit(kGr, kGr));
    REQUIRE(mem::heap_committed() == kGr && mem::heap_commit(kGr, kGr));
    REQUIRE(mem::heap_committed() == kGr);
    REQUIRE(mem::is_mapped(alias, kGr));
    byte(mem::layout().heap_base + kGr) = 0x11;
    REQUIRE(byte(alias) == 0x11);
    byte(alias + 1) = 0x22;
    REQUIRE(byte(mem::layout().heap_base + kGr + 1) == 0x22);
    const uint64_t read_only = mem::heap_alias(kGr, kGr, 0, mem::Prot::R);
    REQUIRE(read_only && access_faults(read_only, true) && byte(read_only) == 0x11);
    REQUIRE(!mem::heap_alias(0, kGr, alias));  // exact alias collision must not replace the first view
    REQUIRE(byte(alias + 1) == 0x22);
    void* private_view = mem::heap_private_view(kGr, 7);
    REQUIRE(private_view);
    auto* private_bytes = static_cast<volatile uint8_t*>(private_view);
    private_bytes[2] = 0x33;
    REQUIRE(byte(alias + 2) == 0x33);
    REQUIRE(mem::protect(mem::layout().heap_base + kGr, host_page, mem::Prot::R));
    byte(alias) = 0x44;
    REQUIRE(byte(mem::layout().heap_base + kGr) == 0x44 && access_faults(mem::layout().heap_base + kGr, true));
    REQUIRE(mem::heap_decommit(kGr, host_page));
    REQUIRE(mem::heap_committed() == kGr - host_page && access_faults(mem::layout().heap_base + kGr, false));
    REQUIRE(byte(alias) == 0x44 && private_bytes[2] == 0x33);
    byte(alias) = 0x66;
    REQUIRE(mem::heap_commit(kGr, host_page));
    REQUIRE(byte(mem::layout().heap_base + kGr) == 0x66 && mem::heap_committed() == kGr);
    REQUIRE(!mem::decommit(alias, host_page));

    const uint64_t before_commit = mem::heap_alias(0, kGr);
    REQUIRE(before_commit && !mem::is_mapped(mem::layout().heap_base, 1));
    REQUIRE(mem::commit(before_commit, host_page));  // section commit is visible through all views
    byte(before_commit) = 0x77;
    REQUIRE(byte(mem::layout().heap_base) == 0x77 && mem::heap_committed() == kGr);
    uint64_t offset = 0;
    REQUIRE(mem::heap_offset_of(alias + 5, &offset) && offset == kGr + 5);
    REQUIRE(mem::heap_offset_of(mem::layout().heap_base + 3, &offset) && offset == 3);
    REQUIRE(!mem::heap_offset_of(reinterpret_cast<uintptr_t>(private_view), &offset));
    std::vector<std::pair<uint64_t, uint64_t>> ranges;
    mem::heap_alias_ranges(ranges);
    REQUIRE(ranges.size() == 3 && mem::heap_alias_count() == 3);
    REQUIRE(!mem::heap_alias(mem::kPage, kGr));
    REQUIRE(!mem::heap_alias(0, mem::kPage));
    REQUIRE(!mem::heap_alias(0, kGr, mem::layout().alias_base + 1));
    REQUIRE(!mem::heap_commit(4 * kGr, host_page));
    REQUIRE(!mem::heap_decommit(4 * kGr - host_page, 2 * host_page));
    REQUIRE(!mem::heap_private_view(4 * kGr, host_page));
    REQUIRE(!mem::heap_alias_unmap(reinterpret_cast<uintptr_t>(private_view)));
    REQUIRE(mem::heap_private_view_unmap(private_view));
    REQUIRE(!mem::heap_private_view_unmap(private_view));
    REQUIRE(mem::heap_alias_unmap(alias) && !mem::heap_alias_unmap(alias));
    REQUIRE(mem::heap_alias_count() == 2);
    REQUIRE(mem::is_mapped(read_only, kGr) && byte(read_only) == 0x66);
    mem::shutdown();  // also unmaps the two aliases the caller did not explicitly free
    REQUIRE(!mem::heap_exists() && !mem::initialised());
    REQUIRE(mem::reserve_fixed(mem::layout().heap_base, kGr, "heap shutdown cleanup"));
    REQUIRE(mem::reserve_fixed(read_only, kGr, "alias shutdown cleanup"));
    return true;
}

bool init_and_kernel() {
    REQUIRE(mem::reserve_fixed(mem::kStackBase, kGr, "default stack collision"));
    REQUIRE(mem::reserve_fixed(mem::kKernelBase, kGr, "default kernel collision"));
    REQUIRE(mem::commit(mem::kKernelBase, host_page));
    byte(mem::kKernelBase) = 0x58;
    REQUIRE(mem::init({4 * kGr, true}) && mem::init());
    const auto selected = mem::layout();
    REQUIRE(selected.stack_base != mem::kStackBase && selected.kernel_base != mem::kKernelBase);
    REQUIRE(selected.stack_base + mem::kStackSize <= mem::layout().alias_base &&
            selected.kernel_base + mem::kKernelSize <= mem::layout().alias_base);
    REQUIRE(selected.stack_base + mem::kStackSize <= selected.kernel_base ||
            selected.kernel_base + mem::kKernelSize <= selected.stack_base);
    REQUIRE(byte(mem::kKernelBase) == 0x58);
    REQUIRE(mem::layout().stack_base == selected.stack_base && mem::layout().kernel_base == selected.kernel_base);
    REQUIRE(!mem::reserve_fixed(selected.stack_base, kGr, "exact mapping does not relocate"));
    REQUIRE(!mem::release_fixed(selected.stack_base));  // app-owned exact mappings cannot release internal regions
    REQUIRE(mem::commit(selected.stack_base + mem::kStackSize - host_page, host_page));
    byte(selected.stack_base + mem::kStackSize - host_page) = 0x7c;
    const uint64_t first = mem::alloc_kernel(1);
    const uint64_t second = mem::alloc_kernel(host_page + 1, kGr);
    REQUIRE(first == selected.kernel_base && second > first && second % kGr == 0);
    REQUIRE(mem::is_mapped(first, 1) && mem::is_mapped(second, host_page + 1));
    byte(first) = 0x69;
    REQUIRE(!mem::alloc_kernel(1, 3));
    REQUIRE(!mem::alloc_kernel(std::numeric_limits<uint64_t>::max()));
    REQUIRE(!mem::alloc_kernel(1, 1ull << 63));
    REQUIRE(byte(first) == 0x69);
    mem::shutdown();
    REQUIRE(mem::layout().stack_base == mem::kStackBase && mem::layout().kernel_base == mem::kKernelBase);
    REQUIRE(mem::reserve_fixed(selected.stack_base, mem::kStackSize, "selected stack cleanup"));
    REQUIRE(mem::reserve_fixed(selected.kernel_base, mem::kKernelSize, "selected kernel cleanup"));
    mem::shutdown();
    REQUIRE(mem::init());
    REQUIRE(mem::layout().stack_base == mem::kStackBase && mem::layout().kernel_base == mem::kKernelBase);
    return true;
}

bool selection_failure_rollback() {
    // Occupy the entire fallback search domain without committing physical pages.
    constexpr uint64_t begin = 0x1000000000ull, size = mem::kAliasBase - begin;
    void* blocker = mmap(reinterpret_cast<void*>(begin), size, PROT_NONE,
                         MAP_PRIVATE | MAP_ANONYMOUS | 0x100000, -1, 0);  // MAP_FIXED_NOREPLACE
    REQUIRE(blocker != MAP_FAILED);
    if (reinterpret_cast<uintptr_t>(blocker) != begin) {
        munmap(blocker, size);
        REQUIRE(false);
    }
    const bool blocked_kernel = mem::reserve_fixed(mem::kKernelBase, kGr, "kernel selection exhausted");
    const bool failed = blocked_kernel && !mem::init();
    const bool unpublished = !mem::initialised() && mem::layout().stack_base == mem::kStackBase &&
                             mem::layout().kernel_base == mem::kKernelBase;
    const bool rolled_back = failed && mem::reserve_fixed(mem::kStackBase, kGr, "partial stack rolled back");
    const int released = munmap(blocker, size);
    REQUIRE(failed && unpublished && rolled_back && released == 0);
    REQUIRE(mem::reserve_fixed(mem::kHeapBase, kGr, "partial heap capacity rolled back"));
    REQUIRE(mem::reserve_fixed(mem::kAliasBase, kGr, "partial alias capacity rolled back"));
    REQUIRE(mem::reserve_fixed(mem::kRemoteBase, kGr, "partial remote capacity rolled back"));
    mem::shutdown();
    REQUIRE(mem::init());  // a failed attempt must not poison later initialization
    return true;
}

bool heap_collision_and_vm() {
    REQUIRE(mem::init({4 * kGr, false}));
    REQUIRE(mem::reserve_fixed(mem::layout().heap_base, kGr, "heap collision"));
    REQUIRE(mem::commit(mem::layout().heap_base, host_page));
    byte(mem::layout().heap_base) = 0x19;
    REQUIRE(!mem::heap_create(kGr) && !mem::heap_exists() && byte(mem::layout().heap_base) == 0x19);
    REQUIRE(mem::release_fixed(mem::layout().heap_base) && mem::heap_create(kGr));
    const uint64_t a = mem::kMainBase;
    mem::vm_set(a, 3 * mem::kPage, mem::kMemCode, 5);
    mem::vm_set(a + mem::kPage, mem::kPage, mem::kMemCodeData, 3);
    REQUIRE(mem::vm_query(a).size == mem::kPage && mem::vm_query(a).perm == 5);
    REQUIRE(mem::vm_query(a + mem::kPage).state == mem::kMemCodeData);
    REQUIRE(mem::vm_query(a + 2 * mem::kPage).size == mem::kPage);
    mem::vm_set(a + mem::kPage, mem::kPage, mem::kMemFree, 0);
    REQUIRE(mem::vm_query(a + mem::kPage).state == mem::kMemFree);
    REQUIRE(mem::vm_query(a + mem::kPage).size == mem::kPage);
    return true;
}

bool full_address_layout() {
    REQUIRE(mem::init({mem::kHeapMax, true}));
    REQUIRE(mem::reserve_fixed(mem::kMainBase, kGr, "full-layout main"));
    REQUIRE(mem::reserve_fixed(mem::kSdkBase, kGr, "full-layout SDK"));
    REQUIRE(!mem::reserve_fixed(mem::layout().remote_base, mem::kRemoteSize, "remote already owned"));
    REQUIRE(mem::commit(mem::kMainBase, host_page) && mem::commit(mem::kSdkBase, host_page));
    byte(mem::kMainBase) = 0x71;
    byte(mem::kSdkBase) = 0x75;
    REQUIRE(mem::heap_create(0) && mem::heap_reserved() == mem::kHeapMax);
    REQUIRE(mem::heap_commit(0, host_page));
    REQUIRE(mem::heap_commit(mem::kHeapMax - host_page, host_page));
    const uint64_t last = mem::layout().heap_base + mem::kHeapMax - host_page;
    byte(mem::layout().heap_base) = 0x78;
    byte(last) = 0x79;
    const uint64_t alias = mem::heap_alias(mem::kHeapMax - kGr, kGr);
    REQUIRE(alias == mem::layout().alias_base && byte(alias + kGr - host_page) == 0x79);
    byte(alias + kGr - host_page) = 0x7a;
    REQUIRE(byte(last) == 0x7a && byte(mem::kMainBase) == 0x71 && byte(mem::kSdkBase) == 0x75);
    REQUIRE(mem::heap_committed() == 2 * host_page);
    std::puts("PASS: fixed main/SDK + full managed windows + 12 GiB sparse heap coexist; end-of-heap alias coherent");
    return true;
}

bool relocated_managed_regions() {
    const mem::Layout defaults;
    const std::array old{defaults.heap_base, defaults.alias_base, defaults.remote_base,
                         defaults.stack_base, defaults.kernel_base};
    for (const auto at : old) {
        REQUIRE(mem::reserve_fixed(at, kGr, "forced occupied managed default"));
        REQUIRE(mem::commit(at, host_page));
        byte(at) = 0x4d;
    }
    REQUIRE(mem::init());
    const auto selected = mem::layout();
    const std::array bases{selected.heap_base, selected.alias_base, selected.remote_base,
                           selected.stack_base, selected.kernel_base};
    const std::array sizes{mem::kHeapMax, mem::kAliasSize, mem::kRemoteSize, mem::kStackSize, mem::kKernelSize};
    for (size_t i = 0; i < bases.size(); ++i) {
        REQUIRE(bases[i] != old[i] && bases[i] + sizes[i] <= mem::kGuestVaEnd);
        REQUIRE(!mem::reserve_fixed(bases[i] + sizes[i] - kGr, kGr, "complete capacity is held"));
        for (size_t j = 0; j < i; ++j)
            REQUIRE(bases[i] + sizes[i] <= bases[j] || bases[j] + sizes[j] <= bases[i]);
    }
    REQUIRE(!mem::commit(selected.heap_base, host_page));  // reservation is not a heap view yet
    REQUIRE(mem::heap_create(0) && mem::heap_reserved() == mem::kHeapMax);
    REQUIRE(mem::heap_commit(mem::kHeapMax - kGr, kGr));
    const uint64_t last = selected.heap_base + mem::kHeapMax - 8;
    *reinterpret_cast<uint64_t*>(last) = 0xfeed600d;
    const uint64_t a = mem::heap_alias(mem::kHeapMax - kGr, kGr);
    const uint64_t b = mem::heap_alias(mem::kHeapMax - kGr, kGr);
    REQUIRE(a == selected.alias_base && b == a + kGr);
    uint64_t offset = 0;
    REQUIRE(mem::heap_offset_of(a + kGr - 8, &offset) && offset == mem::kHeapMax - 8);
    REQUIRE(*reinterpret_cast<const uint64_t*>(a + kGr - 8) == 0xfeed600d);
    *reinterpret_cast<uint64_t*>(b + kGr - 8) = 0x1234;
    REQUIRE(*reinterpret_cast<const uint64_t*>(last) == 0x1234);
    REQUIRE(mem::heap_alias_unmap(a) && mem::heap_alias_unmap(b));
    REQUIRE(mem::heap_alias(0, 2 * kGr) == selected.alias_base);  // restored fragments coalesce
    REQUIRE(!mem::heap_alias(0, mem::kAliasSize + kGr));
    for (const auto at : old) REQUIRE(byte(at) == 0x4d);
    REQUIRE(mem::layout().heap_base == selected.heap_base && mem::layout().alias_base == selected.alias_base);
    mem::shutdown();
    for (size_t i = 0; i < bases.size(); ++i)
        REQUIRE(mem::reserve_fixed(bases[i], sizes[i], "all selected capacities released on shutdown"));
    return true;
}

#if defined(NXRT_TEST_MMAP_WRAP)
bool capacity_reacquisition() {
    REQUIRE(mem::init());
    const auto selected = mem::layout();
    fault_address = selected.heap_base;
    map_fault = MapFault::RefuseShared;
    REQUIRE(!mem::heap_create(4 * kGr) && !mem::heap_exists());
    REQUIRE(!mem::reserve_fixed(selected.heap_base, kGr, "failed map restored capacity"));
    REQUIRE(mem::heap_create(4 * kGr) && mem::heap_commit(0, kGr));
    fault_address = selected.alias_base;
    map_fault = MapFault::OccupyShared;
    REQUIRE(!mem::heap_alias(0, kGr));  // foreign winner must survive failed reacquisition
    REQUIRE(foreign_mapping == reinterpret_cast<void*>(fault_address));
    byte(fault_address) = 0x68;
    REQUIRE(!mem::init() && !mem::heap_commit(0, host_page));
    mem::shutdown();
    const bool preserved = byte(fault_address) == 0x68;
    const int released = munmap(foreign_mapping, kGr);
    foreign_mapping = nullptr;
    REQUIRE(preserved && released == 0 && mem::init());
    return true;
}
#endif

bool page_policy() {
    uint64_t start = 0, end = 0;
    using nxrt::mem::posix::page_span;
    REQUIRE(page_span(0x10001, 0x3fff, 0x4000, start, end) && start == 0x10000 && end == 0x14000);
    REQUIRE(!page_span(0x10000, 0x1000, 0x4000, start, end));
    REQUIRE(!page_span(0x11000, 0x1000, 0x4000, start, end));
    REQUIRE(page_span(0x11000, 0, 0x4000, start, end) && start == end);
    REQUIRE(page_span(0x10001, 1, 0x1000, start, end) && end - start == 0x1000);
    REQUIRE(!page_span(std::numeric_limits<uint64_t>::max(), 2, 0x4000, start, end));
    REQUIRE(!page_span(0, 1, 0, start, end));
    REQUIRE(!page_span(0, 1, 0x3000, start, end));
    return true;
}
}  // namespace

int main() {
    host_page = static_cast<uint64_t>(sysconf(_SC_PAGESIZE));
    const struct { const char* name; bool (*run)(); } tests[] = {
        {"fixed reservation, protection, discard and bounds", fixed_mappings},
        {"foreign-mapping collision without clobber", external_collision},
        {"coherent heap, aliases and private views", heap_aliases},
        {"selected full stack/kernel, exact collisions and reinitialization", init_and_kernel},
        {"selection exhaustion and partial-init rollback", selection_failure_rollback},
        {"heap collision and Horizon VM metadata", heap_collision_and_vm},
        {"full declared address-space layout", full_address_layout},
        {"relocated full managed capacities and coherent offsets", relocated_managed_regions},
#if defined(NXRT_TEST_MMAP_WRAP)
        {"mapping failure restore and foreign race preservation", capacity_reacquisition},
#endif
        {"4 KiB/16 KiB checked-span policy", page_policy},
    };
    for (const auto& test : tests) {
        mem::shutdown();
        const bool passed = test.run();
        mem::shutdown();
        if (!passed) return 1;
        std::printf("PASS: %s\n", test.name);
    }
    std::printf("PASS: native guest-memory API, host page %llu bytes; 16 KiB policy modeled, not device-validated\n",
                static_cast<unsigned long long>(host_page));
    return 0;
}
