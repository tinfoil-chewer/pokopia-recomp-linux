// SPDX-License-Identifier: GPL-3.0-or-later
// Experimental Android/Linux backend. Not a port of Windows write-watch, config or gauges.
#if !defined(_WIN32)
#include "nxrt/memory.h"
#include "nxrt/log.h"
#include "posix_span.h"

#include <algorithm>
#include <cerrno>
#include <cstdio>
#include <cstring>
#include <map>
#include <mutex>
#include <sys/mman.h>
#include <sys/syscall.h>
#include <unistd.h>
#include <linux/memfd.h>

namespace nxrt::mem {
namespace {

constexpr const char* kTag = "mem";
constexpr uint64_t kVmEnd = kGuestVaEnd;
// Keep fallback regions in the existing guest-pointer envelope, below the fixed image/HLE band.
constexpr uint64_t kInternalBegin = 0x1000000000ull, kInternalEnd = kAliasBase;
// Older kernels may ignore this flag: map_exact also verifies the returned address.
constexpr int kFixedNoReplace = 0x100000;
enum class Kind { Fixed, Internal, HeapReserve, AliasReserve, Heap, Alias, Private, SharedPrimary, SharedAlias };
bool anonymous(Kind kind) { return kind == Kind::Fixed || kind == Kind::Internal; }
bool shared(Kind kind) { return kind == Kind::SharedPrimary || kind == Kind::SharedAlias; }
bool reservation(Kind kind) { return kind == Kind::HeapReserve || kind == Kind::AliasReserve; }
struct Page {
    bool committed = false;
    Prot prot = Prot::None;
};
struct Mapping {
    uint64_t size;
    Kind kind;
    uint64_t offset;
    Prot default_prot;
    std::vector<Page> pages;
};
struct Change {
    uint64_t base;
    size_t first, end;
    Page next;
    std::vector<Page> old;
};

std::mutex g_mutex;
std::map<uint64_t, Mapping> g_maps;
std::map<uint64_t, VmInfo> g_vm;
bool g_inited = false, g_poisoned = false;
bool g_reserve_regions = false;
uint64_t g_default_heap = 0, g_heap_size = 0, g_committed = 0, g_kernel_next = kKernelBase;
Layout g_layout;
int g_fd = -1;
std::map<uint64_t, int> g_shared_fds;
uint64_t g_shared_bytes = 0;
std::vector<bool> g_backed, g_counted;

bool fail(const char* operation, const char* reason) {
    NXLOG_E(kTag, "%s: %s", operation, reason);
    return false;
}
bool os_fail(const char* operation) {
    const int error = errno;
    NXLOG_E(kTag, "%s: %s (errno %d)", operation, std::strerror(error), error);
    return false;
}
uint64_t host_page() {
    static const long value = sysconf(_SC_PAGESIZE);
    return value > 0 ? static_cast<uint64_t>(value) : 0;
}
bool span(uint64_t addr, uint64_t size, uint64_t& start, uint64_t& end) {
    if (g_poisoned) return fail("memory", "an earlier rollback failed; shutdown is required");
    if (!posix::page_span(addr, size, host_page(), start, end))
        return fail("page span", "overflow, invalid host page size, or guest span not host-page aligned");
    return true;
}
int protection(Prot p) {
    switch (p) {
        case Prot::R: return PROT_READ;
        case Prot::RW: return PROT_READ | PROT_WRITE;
        case Prot::RX: return PROT_READ | PROT_EXEC;
        case Prot::RWX: return PROT_READ | PROT_WRITE | PROT_EXEC;
        case Prot::None: return PROT_NONE;
    }
    return PROT_NONE;
}
void* pointer(uint64_t a) { return reinterpret_cast<void*>(static_cast<uintptr_t>(a)); }
uint64_t address(void* p) { return reinterpret_cast<uintptr_t>(p); }
uint64_t round_up(uint64_t n, uint64_t alignment) { return (n + alignment - 1) & ~(alignment - 1); }

void log_overlaps(uint64_t at, uint64_t size) {
    FILE* maps = std::fopen("/proc/self/maps", "r");
    if (!maps) {
        os_fail("open own-process mapping metadata");
        return;
    }
    char line[2048];
    size_t overlaps = 0;
    while (std::fgets(line, sizeof line, maps)) {
        unsigned long long first = 0, last = 0, offset = 0;
        char perms[5]{};
        int name_offset = 0;
        if (std::sscanf(line, "%llx-%llx %4s %llx %*s %*s %n",
                        &first, &last, perms, &offset, &name_offset) != 4 ||
            first >= at + size || last <= at) continue;
        ++overlaps;
        if (overlaps > 16) continue;
        char* name = line + name_offset;
        name[std::strcspn(name, "\r\n")] = 0;
        // Only a label/basename, never an app-private directory or a full maps dump.
        const char* label = std::strrchr(name, '/');
        label = label ? label + 1 : (*name ? name : "anonymous");
        NXLOG_E(kTag, "own-process overlap [0x%llx,0x%llx) %s offset=0x%llx backing=%.160s",
                first, last, perms, offset, label);
    }
    if (std::ferror(maps)) os_fail("read own-process mapping metadata");
    std::fclose(maps);
    NXLOG_E(kTag, "own-process overlaps: %zu (at most 16 shown)", overlaps);
}

void* map_exact(uint64_t at, uint64_t size, int flags, int fd = -1, uint64_t offset = 0) {
    void* p = mmap(pointer(at), size, PROT_NONE, flags | kFixedNoReplace, fd, static_cast<off_t>(offset));
    if (p == MAP_FAILED) {
        const int error = errno;
        NXLOG_E(kTag, "mmap fixed (no replacement) addr=0x%llx length=0x%llx: %s (errno %d)",
                static_cast<unsigned long long>(at), static_cast<unsigned long long>(size),
                std::strerror(error), error);
        if (error == EEXIST) log_overlaps(at, size);
        errno = error;
        return nullptr;
    }
    if (address(p) != at) {
        if (munmap(p, size)) {
            os_fail("munmap refused non-fixed result; retained for shutdown");
            g_maps.emplace(address(p), Mapping{size, Kind::Fixed, 0, Prot::None,
                                                std::vector<Page>(size / host_page())});
            g_poisoned = true;
        }
        fail("mmap fixed", "kernel did not honor the requested address; existing mappings were not replaced");
        errno = ENOTSUP;
        return nullptr;
    }
    return p;
}

Mapping* containing(uint64_t start, uint64_t end, uint64_t& base) {
    auto it = g_maps.upper_bound(start);
    if (it == g_maps.begin()) return nullptr;
    --it;
    if (start - it->first >= it->second.size || end - it->first > it->second.size) return nullptr;
    base = it->first;
    return &it->second;
}

void change(std::vector<Change>& changes, uint64_t base, size_t page, Page next) {
    if (!changes.empty()) {
        auto& last = changes.back();
        if (last.base == base && last.end == page &&
            last.next.committed == next.committed && last.next.prot == next.prot) {
            ++last.end;
            return;
        }
    }
    changes.push_back({base, page, page + 1, next, {}});
}

void rollback(const std::vector<Change>& changes, size_t count) {
    while (count) {
        const Change& c = changes[--count];
        for (size_t first = 0; first < c.old.size();) {
            size_t end = first + 1;
            while (end < c.old.size() && c.old[end].prot == c.old[first].prot) ++end;
            if (mprotect(pointer(c.base + (c.first + first) * host_page()),
                         (end - first) * host_page(), protection(c.old[first].prot))) {
                os_fail("mprotect rollback; backend unusable until shutdown");
                g_poisoned = true;
            }
            first = end;
        }
    }
}

bool apply(std::vector<Change>& changes, bool discard = false) {
    for (auto& c : changes) {
        const auto& pages = g_maps.at(c.base).pages;
        c.old.assign(pages.begin() + c.first, pages.begin() + c.end);
    }
    size_t applied = 0;
    for (const auto& c : changes) {
        if (mprotect(pointer(c.base + c.first * host_page()), (c.end - c.first) * host_page(),
                     protection(c.next.prot))) {
            os_fail("mprotect");
            rollback(changes, applied + 1);
            return false;
        }
        ++applied;
    }
    if (discard && !changes.empty()) {
        const auto& c = changes.front();
        if (madvise(pointer(c.base + c.first * host_page()), (c.end - c.first) * host_page(), MADV_DONTNEED)) {
            os_fail("madvise decommit");
            rollback(changes, applied);
            return false;
        }
    }
    for (const auto& c : changes) {
        auto& pages = g_maps.at(c.base).pages;
        std::fill(pages.begin() + c.first, pages.begin() + c.end, c.next);
    }
    return true;
}

bool reserve_locked(uint64_t addr, uint64_t size, Kind kind = Kind::Fixed) {
    uint64_t start = 0, end = 0;
    if (!addr || !size || addr % kAllocGranularity || !span(addr, size, start, end))
        return fail("reserve_fixed", "nonempty 64 KiB-aligned address and host-aligned guest span required");
    if (!map_exact(addr, end - start, MAP_PRIVATE | MAP_ANONYMOUS)) return false;
    g_maps.emplace(addr, Mapping{end - start, kind, 0, Prot::RW,
                                std::vector<Page>(reservation(kind) ? 0 : (end - start) / host_page())});
    return true;
}

uint64_t select_region(uint64_t preferred, uint64_t size, Kind kind) {
    for (unsigned attempt = 0; attempt < 8; ++attempt) {
        FILE* maps = std::fopen("/proc/self/maps", "r");
        if (!maps) { os_fail("open own-process maps for region selection"); return 0; }
        std::vector<std::pair<uint64_t, uint64_t>> occupied;
        char line[2048];
        bool preferred_free = true;
        while (std::fgets(line, sizeof line, maps)) {
            unsigned long long first = 0, last = 0;
            if (std::sscanf(line, "%llx-%llx", &first, &last) != 2 || last <= first) {
                fail("region selection", "invalid own-process mapping metadata");
                std::fclose(maps);
                return 0;
            }
            if (first < preferred + size && last > preferred) preferred_free = false;
            if (first < kInternalEnd && last > kInternalBegin)
                occupied.emplace_back(std::max<uint64_t>(first, kInternalBegin),
                                      std::min<uint64_t>(last, kInternalEnd));
            // A long mapping label must not make its continuation look like a new VMA.
            while (!std::strchr(line, '\n') && !std::feof(maps))
                if (!std::fgets(line, sizeof line, maps)) break;
        }
        const bool read_failed = std::ferror(maps);
        if (read_failed) os_fail("read own-process maps for region selection");
        std::fclose(maps);
        if (read_failed) return 0;
        uint64_t candidate = preferred_free ? preferred : 0;
        if (!candidate) {
            std::sort(occupied.begin(), occupied.end());
            uint64_t end = kInternalEnd;
            for (auto it = occupied.rbegin(); it != occupied.rend(); ++it) {
                if (it->second < end && size <= end - it->second) {
                    const uint64_t at = (end - size) & ~(kAllocGranularity - 1);
                    if (at >= it->second) { candidate = at; break; }
                }
                end = std::min(end, it->first);
            }
            if (!candidate && size <= end - kInternalBegin)
                candidate = (end - size) & ~(kAllocGranularity - 1);
        }
        if (!candidate) { fail("region selection", "no complete internal region fits inside guest VA policy"); return 0; }
        if (reserve_locked(candidate, size, kind)) return candidate;
        if (errno != EEXIST || g_poisoned) return 0;
        // The snapshot is advisory; only the non-replacing mmap owns the range. Retry a racing collision.
    }
    fail("region selection", "repeated mapping races; no layout published");
    return 0;
}

bool commit_locked(uint64_t addr, uint64_t size, Prot p) {
    uint64_t start = 0, end = 0, base = 0;
    if (!span(addr, size, start, end)) return false;
    if (start == end) return true;
    Mapping* target = containing(start, end, base);
    if (!target) return fail("commit", "range is not inside one owned mapping");
    if (shared(target->kind)) return fail("commit", "shared memory is already committed");
    if (reservation(target->kind)) return fail("commit", "capacity reservation requires a heap/view operation");
    std::vector<Change> changes;
    if (anonymous(target->kind)) {
        changes.push_back({base, (start - base) / host_page(), (end - base) / host_page(), {true, p}, {}});
    } else {
        const uint64_t section_start = target->offset + start - base;
        const uint64_t section_end = section_start + end - start;
        for (const auto& [view, m] : g_maps) {
            if (anonymous(m.kind) || reservation(m.kind) || shared(m.kind)) continue;
            const uint64_t first = std::max(section_start, m.offset);
            const uint64_t limit = std::min(section_end, m.offset + m.size);
            for (uint64_t off = first; off < limit; off += host_page()) {
                if (view == base || !g_backed[off / host_page()])
                    change(changes, view, (off - m.offset) / host_page(),
                           {true, view == base ? p : m.default_prot});
            }
        }
        if (!apply(changes)) return false;
        std::fill(g_backed.begin() + section_start / host_page(),
                  g_backed.begin() + section_end / host_page(), true);
        return true;
    }
    return apply(changes);
}

void record_reservation(uint64_t at, uint64_t size, Kind kind) {
    auto next = g_maps.lower_bound(at);
    if (next != g_maps.begin()) {
        const auto prev = std::prev(next);
        if (prev->second.kind == kind && prev->first + prev->second.size == at) {
            at = prev->first;
            size += prev->second.size;
            g_maps.erase(prev);
        }
    }
    if (next != g_maps.end() && next->second.kind == kind && at + size == next->first) {
        size += next->second.size;
        g_maps.erase(next);
    }
    g_maps.emplace(at, Mapping{size, kind, 0, Prot::None, {}});
}

bool restore_reservation(uint64_t at, uint64_t size, Kind kind) {
    if (!map_exact(at, size, MAP_PRIVATE | MAP_ANONYMOUS)) {
        g_poisoned = true;
        return fail("restore capacity", "exact reacquisition failed; shutdown required, foreign mappings retained");
    }
    record_reservation(at, size, kind);
    return true;
}

void* map_reserved(uint64_t at, uint64_t size, Kind kind, int fd, uint64_t offset) {
    uint64_t base = 0;
    Mapping* held = containing(at, at + size, base);
    if (!held || held->kind != kind) {
        fail("map capacity", "target is not a free owned capacity span");
        return nullptr;
    }
    const uint64_t end = base + held->size;
    if (munmap(pointer(at), size)) { os_fail("release capacity span"); return nullptr; }
    g_maps.erase(base);
    if (base < at) record_reservation(base, at - base, kind);
    if (at + size < end) record_reservation(at + size, end - at - size, kind);
    void* result = map_exact(at, size, MAP_SHARED, fd, offset);
    if (!result) restore_reservation(at, size, kind);
    return result;
}

bool unmap_locked(uint64_t addr, Kind kind);
bool release_alias(uint64_t at) {
    const auto it = g_maps.find(at);
    if (it == g_maps.end() || it->second.kind != Kind::Alias)
        return fail("unmap alias", "no owned alias starts here");
    const uint64_t size = it->second.size;
    if (!unmap_locked(at, Kind::Alias)) return false;
    if (g_reserve_regions && at >= g_layout.alias_base &&
        at - g_layout.alias_base < kAliasSize)
        return restore_reservation(at, size, Kind::AliasReserve);
    return true;
}

uint64_t alias_locked(uint64_t offset, uint64_t size, uint64_t at, Prot p, Kind kind) {
    if (g_poisoned || g_fd < 0 || !size || offset % kAllocGranularity || offset > g_heap_size ||
        size > g_heap_size - offset ||
        (kind == Kind::Alias && (size % kAllocGranularity || at % kAllocGranularity || (!at && size > kAliasSize)))) {
        fail("heap view", "invalid backing, range or 64 KiB alignment");
        return 0;
    }
    const uint64_t mapped_size = round_up(size, host_page());
    void* result = nullptr;
    if (kind == Kind::Private) {
        result = mmap(nullptr, mapped_size, PROT_NONE, MAP_SHARED, g_fd, static_cast<off_t>(offset));
        if (result == MAP_FAILED) {
            os_fail("mmap private heap view");
            return 0;
        }
        at = address(result);
    } else if (at) {
        if (at >= posix::kAddressLimit || size > posix::kAddressLimit - at) {
            fail("heap_alias", "address overflow");
            return 0;
        }
        if (g_reserve_regions && at >= g_layout.alias_base && at - g_layout.alias_base < kAliasSize)
            result = map_reserved(at, mapped_size, Kind::AliasReserve, g_fd, offset);
        else
            result = map_exact(at, mapped_size, MAP_SHARED, g_fd, offset);
    } else if (g_reserve_regions) {
        for (auto it = g_maps.lower_bound(g_layout.alias_base); it != g_maps.end() &&
             it->first < g_layout.alias_base + kAliasSize; ++it) {
            if (it->second.kind != Kind::AliasReserve || it->second.size < mapped_size) continue;
            at = it->first;
            result = map_reserved(at, mapped_size, Kind::AliasReserve, g_fd, offset);
            break;
        }
    } else {
        for (uint64_t candidate = g_layout.alias_base; candidate <= g_layout.alias_base + kAliasSize - size;) {
            auto next = g_maps.upper_bound(candidate);
            if (next != g_maps.begin()) {
                const auto prev = std::prev(next);
                if (candidate - prev->first < prev->second.size) {
                    candidate = round_up(prev->first + prev->second.size, kAllocGranularity);
                    continue;
                }
            }
            if (next != g_maps.end() && next->first - candidate < size) {
                candidate = round_up(next->first + next->second.size, kAllocGranularity);
                continue;
            }
            result = map_exact(candidate, mapped_size, MAP_SHARED, g_fd, offset);
            if (result) {
                at = candidate;
                break;
            }
            // External collisions must not turn a bounded probe into a scan of 8 GiB.
            fail("heap_alias", "automatic candidate occupied; supply an explicit free target");
            return 0;
        }
    }
    if (!result) {
        fail("heap view", "no free exact address");
        return 0;
    }
    g_maps.emplace(at, Mapping{mapped_size, kind, offset, p, std::vector<Page>(mapped_size / host_page())});
    std::vector<Change> changes;
    for (size_t page = 0; page < mapped_size / host_page(); ++page)
        if (g_backed[offset / host_page() + page]) change(changes, at, page, {true, p});
    if (!apply(changes)) {
        if (kind == Kind::Alias) {
            release_alias(at);
        } else if (munmap(result, mapped_size)) {
            os_fail("munmap failed heap view; retained for shutdown");
            g_poisoned = true;
        } else {
            g_maps.erase(at);
        }
        return 0;
    }
    return at;
}

bool unmap_locked(uint64_t addr, Kind kind) {
    auto it = g_maps.find(addr);
    if (it == g_maps.end() || it->second.kind != kind) return fail("unmap", "no matching owned mapping starts here");
    if (munmap(pointer(addr), it->second.size)) return os_fail("munmap");
    g_maps.erase(it);
    return true;
}
}  // namespace

bool init(const Config& cfg) {
    std::lock_guard lock(g_mutex);
    if (g_inited) return !g_poisoned || fail("init", "backend unusable until shutdown");
    uint64_t start = 0, end = 0;
    if (!span(kKernelBase, kKernelSize, start, end)) return false;
    const uint64_t heap = cfg.heap_reserve ? cfg.heap_reserve : kHeapMax;
    if (heap > kHeapMax) return fail("init", "configured heap exceeds the guest heap region");
    Layout selected;
    if (cfg.reserve_regions) {
        const struct Request { uint64_t Layout::*base; uint64_t size; Kind kind; } requests[] = {
            {&Layout::heap_base, kHeapMax, Kind::HeapReserve},
            {&Layout::alias_base, kAliasSize, Kind::AliasReserve},
            {&Layout::remote_base, kRemoteSize, Kind::Internal},
            {&Layout::stack_base, kStackSize, Kind::Internal},
            {&Layout::kernel_base, kKernelSize, Kind::Internal},
        };
        size_t acquired = 0;
        for (const auto& request : requests) {
            const uint64_t at = select_region(selected.*request.base, request.size, request.kind);
            if (!at) {
                while (acquired) {
                    const auto& prior = requests[--acquired];
                    if (!unmap_locked(selected.*prior.base, prior.kind)) g_poisoned = true;
                }
                return false;
            }
            selected.*request.base = at;
            ++acquired;
        }
    }
    g_layout = selected;
    g_reserve_regions = cfg.reserve_regions;
    g_default_heap = round_up(heap, kAllocGranularity);
    g_kernel_next = selected.kernel_base;
    g_inited = true;
    NXLOG_I(kTag, "POSIX memory initialized: host page %llu, guest page %llu; sub-host-page changes are rejected",
            static_cast<unsigned long long>(host_page()), static_cast<unsigned long long>(kPage));
    NXLOG_I(kTag, "selected full regions: stack=0x%llx length=0x%llx; kernel=0x%llx length=0x%llx; reserved=%d",
            static_cast<unsigned long long>(g_layout.stack_base), static_cast<unsigned long long>(kStackSize),
            static_cast<unsigned long long>(g_layout.kernel_base), static_cast<unsigned long long>(kKernelSize),
            cfg.reserve_regions);
    NXLOG_I(kTag, "selected managed VA: heap=0x%llx +12 GiB; alias=0x%llx +8 GiB; remote=0x%llx +4 GiB",
            static_cast<unsigned long long>(g_layout.heap_base), static_cast<unsigned long long>(g_layout.alias_base),
            static_cast<unsigned long long>(g_layout.remote_base));
    return true;
}

void shutdown() {
    std::lock_guard lock(g_mutex);
    for (auto it = g_maps.begin(); it != g_maps.end();) {
        if (munmap(pointer(it->first), it->second.size)) {
            os_fail("shutdown munmap; mapping retained for retry");
            g_poisoned = true;
            return;
        }
        it = g_maps.erase(it);
    }
    if (g_fd >= 0 && close(g_fd)) os_fail("close heap memfd");
    g_fd = -1;
    for (const auto& [primary, fd] : g_shared_fds) {
        (void)primary;
        if (close(fd)) os_fail("close shared memfd");
    }
    g_shared_fds.clear();
    g_shared_bytes = 0;
    g_heap_size = g_default_heap = g_committed = 0;
    g_backed.clear();
    g_counted.clear();
    g_vm.clear();
    g_kernel_next = kKernelBase;
    g_layout = {};
    g_reserve_regions = false;
    g_inited = g_poisoned = false;
}
bool initialised() { std::lock_guard lock(g_mutex); return g_inited; }
Layout layout() { std::lock_guard lock(g_mutex); return g_layout; }

bool reserve_fixed(uint64_t addr, uint64_t size, const char* tag) {
    std::lock_guard lock(g_mutex);
    NXLOG_D(kTag, "reserve_fixed: %s", tag ? tag : "");
    return reserve_locked(addr, size);
}
bool release_fixed(uint64_t addr) {
    std::lock_guard lock(g_mutex);
    return unmap_locked(addr, Kind::Fixed);
}
bool commit(uint64_t addr, uint64_t size, Prot p) {
    std::lock_guard lock(g_mutex);
    return commit_locked(addr, size, p);
}
bool decommit(uint64_t addr, uint64_t size) {
    std::lock_guard lock(g_mutex);
    uint64_t start = 0, end = 0, base = 0;
    if (!span(addr, size, start, end)) return false;
    if (start == end) return true;
    Mapping* m = containing(start, end, base);
    if (!m || !anonymous(m->kind)) return fail("decommit", "requires an owned anonymous reservation; use heap_decommit for heap");
    std::vector<Change> changes{{base, (start - base) / host_page(), (end - base) / host_page(), {}, {}}};
    return apply(changes, true);
}
bool protect(uint64_t addr, uint64_t size, Prot p) {
    std::lock_guard lock(g_mutex);
    uint64_t start = 0, end = 0, base = 0;
    if (!span(addr, size, start, end)) return false;
    if (start == end) return true;
    Mapping* m = containing(start, end, base);
    if (!m) return fail("protect", "range is not inside one owned mapping");
    if (reservation(m->kind)) return fail("protect", "capacity reservation has no committed pages");
    const size_t first = (start - base) / host_page(), last = (end - base) / host_page();
    for (size_t page = first; page < last; ++page)
        if (!m->pages[page].committed) return fail("protect", "range contains an uncommitted page; no protection changed");
    std::vector<Change> changes{{base, first, last, {true, p}, {}}};
    return apply(changes);
}
namespace {
bool accessible_locked(uint64_t addr, uint64_t size, bool writable) {
    if (g_poisoned || addr >= posix::kAddressLimit || size > posix::kAddressLimit - addr) return false;
    if (!size) return true;
    const uint64_t end = addr + size;
    for (uint64_t current = addr; current < end;) {
        uint64_t base = 0;
        Mapping* m = containing(current, current + 1, base);
        if (!m) return false;
        if (reservation(m->kind)) return false;
        const uint64_t limit = std::min(end, base + m->size);
        for (uint64_t page = (current - base) / host_page(); page < round_up(limit - base, host_page()) / host_page(); ++page) {
            const auto& p = m->pages[page];
            if (!p.committed || p.prot == Prot::None ||
                (writable && p.prot != Prot::RW && p.prot != Prot::RWX)) return false;
        }
        current = limit;
    }
    return true;
}
}
bool is_mapped(uint64_t addr, uint64_t size) {
    std::lock_guard lock(g_mutex);
    return accessible_locked(addr, size, false);
}
bool copy_to_guest(uint64_t addr, const void* source, uint64_t size) {
    std::lock_guard lock(g_mutex);
    if ((size && !source) || !accessible_locked(addr, size, true))
        return fail("copy_to_guest", "range is not owned, committed writable memory or source is null");
    if (size) std::memcpy(pointer(addr), source, size);
    return true;
}
bool copy_to_guest(std::span<const GuestWrite> writes) {
    std::lock_guard lock(g_mutex);
    for (const auto& write : writes)
        if ((write.size && !write.source) || !accessible_locked(write.addr, write.size, true))
            return fail("copy_to_guest batch", "destination is not owned writable memory or source is null; nothing copied");
    for (const auto& write : writes)
        if (write.size) std::memcpy(pointer(write.addr), write.source, write.size);
    return true;
}
bool zero_guest(uint64_t addr, uint64_t size) {
    std::lock_guard lock(g_mutex);
    if (!accessible_locked(addr, size, true))
        return fail("zero_guest", "range is not owned, committed writable memory; nothing cleared");
    if (size) std::memset(pointer(addr), 0, size);
    return true;
}
bool copy_from_guest(uint64_t addr, void* destination, uint64_t size) {
    std::lock_guard lock(g_mutex);
    if ((size && !destination) || !accessible_locked(addr, size, false))
        return fail("copy_from_guest", "range is not owned, committed readable memory or destination is null");
    if (size) std::memcpy(destination, pointer(addr), size);
    return true;
}
bool atomic_load_u32(uint64_t addr, uint32_t& value) {
    std::lock_guard lock(g_mutex);
    if ((addr & 3) || !accessible_locked(addr, sizeof(uint32_t), false)) return false;
    value = __atomic_load_n(static_cast<const uint32_t*>(pointer(addr)), __ATOMIC_SEQ_CST);
    return true;
}
bool atomic_store_u32(uint64_t addr, uint32_t value) {
    std::lock_guard lock(g_mutex);
    if ((addr & 3) || !accessible_locked(addr, sizeof(uint32_t), true)) return false;
    __atomic_store_n(static_cast<uint32_t*>(pointer(addr)), value, __ATOMIC_SEQ_CST);
    return true;
}
AtomicCompareExchange atomic_compare_exchange_u32(uint64_t addr, uint32_t& expected, uint32_t desired) {
    std::lock_guard lock(g_mutex);
    if ((addr & 3) || !accessible_locked(addr, sizeof(uint32_t), true))
        return AtomicCompareExchange::Inaccessible;
    return __atomic_compare_exchange_n(static_cast<uint32_t*>(pointer(addr)), &expected, desired, false,
                                       __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST)
        ? AtomicCompareExchange::Exchanged : AtomicCompareExchange::Different;
}
uint64_t alloc_kernel(uint64_t size, uint64_t align) {
    if (!init()) return 0;
    std::lock_guard lock(g_mutex);
    if (!align) align = kPage;
    if (align & (align - 1)) { fail("alloc_kernel", "alignment is not a power of two"); return 0; }
    align = std::max(align, host_page());
    if (!size) size = 1;
    if (size > kKernelSize || align > kKernelSize) { fail("alloc_kernel", "size or alignment exceeds region"); return 0; }
    size = round_up(size, host_page());
    const uint64_t at = round_up(g_kernel_next, align);
    if (at > g_layout.kernel_base + kKernelSize || size > g_layout.kernel_base + kKernelSize - at) {
        fail("alloc_kernel", "kernel region exhausted");
        return 0;
    }
    if (!commit_locked(at, size, Prot::RW)) return 0;
    g_kernel_next = at + size;
    return at;
}

uint64_t shared_create(uint64_t size) {
    if (!init()) return 0;
    std::lock_guard lock(g_mutex);
    if (g_poisoned || !size || size % kPage || size % host_page() ||
        size > kKernelSize - g_shared_bytes) {
        fail("shared_create", "invalid alignment/size, exhausted shared budget or unusable backend");
        return 0;
    }
    const int fd = static_cast<int>(syscall(SYS_memfd_create, "nxrt-shared-memory", MFD_CLOEXEC));
    if (fd < 0) { os_fail("memfd_create shared memory"); return 0; }
    if (ftruncate(fd, static_cast<off_t>(size))) {
        os_fail("ftruncate shared memory");
        if (close(fd)) os_fail("close failed shared memfd");
        return 0;
    }
    void* view = mmap(nullptr, size, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    if (view == MAP_FAILED) {
        os_fail("mmap shared primary");
        if (close(fd)) os_fail("close failed shared memfd");
        return 0;
    }
    const auto primary = address(view);
    g_maps.emplace(primary, Mapping{size, Kind::SharedPrimary, 0, Prot::RW,
                                    std::vector<Page>(size / host_page(), {true, Prot::RW})});
    g_shared_fds.emplace(primary, fd);
    g_shared_bytes += size;
    return primary;
}

bool shared_map(uint64_t primary, uint64_t size, uint64_t at, Prot permission) {
    std::lock_guard lock(g_mutex);
    const auto backing = g_maps.find(primary);
    const auto fd = g_shared_fds.find(primary);
    if (g_poisoned || backing == g_maps.end() || backing->second.kind != Kind::SharedPrimary ||
        fd == g_shared_fds.end() || size != backing->second.size ||
        !at || at % kPage || at % host_page() || at >= kVmEnd || size > kVmEnd - at ||
        (permission != Prot::R && permission != Prot::RW))
        return fail("shared_map", "invalid backing, range or permissions");
    const bool reserved_alias = g_reserve_regions && at >= g_layout.alias_base &&
        at - g_layout.alias_base < kAliasSize;
    void* view = reserved_alias ? map_reserved(at, size, Kind::AliasReserve, fd->second, 0) :
                                map_exact(at, size, MAP_SHARED, fd->second);
    if (!view) return false;
    g_maps.emplace(at, Mapping{size, Kind::SharedAlias, primary, permission,
                              std::vector<Page>(size / host_page())});
    std::vector<Change> changes{{at, 0, static_cast<size_t>(size / host_page()),
                                  {true, permission}, {}}};
    if (apply(changes)) return true;
    if (unmap_locked(at, Kind::SharedAlias) && reserved_alias)
        restore_reservation(at, size, Kind::AliasReserve);
    return false;
}

bool shared_unmap(uint64_t primary, uint64_t size, uint64_t at) {
    std::lock_guard lock(g_mutex);
    const auto view = g_maps.find(at);
    if (g_poisoned || view == g_maps.end() || view->second.kind != Kind::SharedAlias ||
        view->second.offset != primary || view->second.size != size)
        return fail("shared_unmap", "no matching shared-object view");
    if (!unmap_locked(at, Kind::SharedAlias)) return false;
    if (g_reserve_regions && at >= g_layout.alias_base && at - g_layout.alias_base < kAliasSize)
        return restore_reservation(at, size, Kind::AliasReserve);
    return true;
}

bool heap_create(uint64_t reserve_bytes) {
    if (!init()) return false;
    std::lock_guard lock(g_mutex);
    if (g_heap_size) return true;
    const uint64_t want = reserve_bytes ? reserve_bytes : g_default_heap;
    if (!want || want > kHeapMax || g_poisoned) return fail("heap_create", "invalid heap size or unusable backend");
    const uint64_t size = round_up(want, kAllocGranularity);
    const int fd = static_cast<int>(syscall(SYS_memfd_create, "nxrt-guest-heap", MFD_CLOEXEC));
    if (fd < 0) return os_fail("memfd_create (required for coherent aliases)");
    if (ftruncate(fd, static_cast<off_t>(size))) {
        os_fail("ftruncate heap memfd");
        if (close(fd)) os_fail("close failed heap memfd");
        return false;
    }
    void* view = g_reserve_regions ?
        map_reserved(g_layout.heap_base, size, Kind::HeapReserve, fd, 0) :
        map_exact(g_layout.heap_base, size, MAP_SHARED, fd);
    if (!view) {
        if (close(fd)) os_fail("close failed heap memfd");
        return false;
    }
    g_maps.emplace(g_layout.heap_base, Mapping{size, Kind::Heap, 0, Prot::RW, std::vector<Page>(size / host_page())});
    g_fd = fd;
    g_heap_size = size;
    g_backed.assign(size / host_page(), false);
    g_counted.assign(size / host_page(), false);
    return true;
}
bool heap_exists() { std::lock_guard lock(g_mutex); return g_heap_size != 0; }
uint64_t heap_reserved() { std::lock_guard lock(g_mutex); return g_heap_size; }
bool heap_commit(uint64_t offset, uint64_t size) {
    std::lock_guard lock(g_mutex);
    if (!g_heap_size || offset > g_heap_size || size > g_heap_size - offset) return fail("heap_commit", "range outside heap");
    uint64_t start = 0, end = 0;
    if (!span(offset, size, start, end) || !commit_locked(g_layout.heap_base + offset, size, Prot::RW)) return false;
    for (size_t page = start / host_page(); page < end / host_page(); ++page) {
        if (!g_counted[page]) g_committed += host_page();
        g_counted[page] = true;
    }
    return true;
}
bool heap_decommit(uint64_t offset, uint64_t size) {
    std::lock_guard lock(g_mutex);
    if (!g_heap_size || offset > g_heap_size || size > g_heap_size - offset) return fail("heap_decommit", "range outside heap");
    uint64_t start = 0, end = 0;
    if (!span(offset, size, start, end)) return false;
    std::vector<Change> changes;
    const auto& m = g_maps.at(g_layout.heap_base);
    for (size_t page = start / host_page(); page < end / host_page(); ++page)
        if (g_counted[page]) change(changes, g_layout.heap_base, page, {m.pages[page].committed, Prot::None});
    if (!apply(changes)) return false;
    for (size_t page = start / host_page(); page < end / host_page(); ++page) {
        if (g_counted[page]) g_committed -= host_page();
        g_counted[page] = false;
    }
    return true;
}
uint64_t heap_committed() {
    std::lock_guard lock(g_mutex);
    return g_committed;
}
uint64_t heap_alias(uint64_t offset, uint64_t size, uint64_t at, Prot p) {
    std::lock_guard lock(g_mutex);
    return alias_locked(offset, size, at, p, Kind::Alias);
}
bool heap_alias_unmap(uint64_t view_addr) {
    std::lock_guard lock(g_mutex);
    return release_alias(view_addr);
}
void* heap_private_view(uint64_t offset, uint64_t size) {
    std::lock_guard lock(g_mutex);
    return pointer(alias_locked(offset, size, 0, Prot::RW, Kind::Private));
}
bool heap_private_view_unmap(void* view) {
    std::lock_guard lock(g_mutex);
    return unmap_locked(address(view), Kind::Private);
}
size_t heap_alias_count() {
    std::lock_guard lock(g_mutex);
    return std::count_if(g_maps.begin(), g_maps.end(), [](const auto& entry) { return entry.second.kind == Kind::Alias; });
}
void heap_alias_ranges(std::vector<std::pair<uint64_t, uint64_t>>& out) {
    std::lock_guard lock(g_mutex);
    for (const auto& [base, m] : g_maps) {
        (void)base;
        if (m.kind == Kind::Alias) out.emplace_back(m.offset, m.size);
    }
}
bool heap_offset_of(uint64_t addr, uint64_t* offset) {
    if (!offset) return fail("heap_offset_of", "null output");
    std::lock_guard lock(g_mutex);
    uint64_t base = 0;
    if (addr >= posix::kAddressLimit) return false;
    Mapping* m = containing(addr, addr + 1, base);
    if (!m || (m->kind != Kind::Heap && m->kind != Kind::Alias)) return false;
    *offset = m->offset + addr - base;
    return true;
}

void vm_set(uint64_t addr, uint64_t size, uint32_t state, uint32_t perm) {
    if (!size) return;
    if (addr >= kVmEnd || size > kVmEnd - addr) { fail("vm_set", "range outside guest address space"); return; }
    std::lock_guard lock(g_mutex);
    const uint64_t end = addr + size;
    auto it = g_vm.lower_bound(addr);
    if (it != g_vm.begin() && std::prev(it)->second.addr + std::prev(it)->second.size > addr) --it;
    while (it != g_vm.end() && it->first < end) {
        const VmInfo block = it->second;
        it = g_vm.erase(it);
        if (block.addr < addr) g_vm.emplace(block.addr, VmInfo{block.addr, addr - block.addr, block.state, block.perm});
        if (block.addr + block.size > end) g_vm.emplace(end, VmInfo{end, block.addr + block.size - end, block.state, block.perm});
    }
    if (state != kMemFree) g_vm.emplace(addr, VmInfo{addr, size, state, perm});
}
VmInfo vm_query(uint64_t addr) {
    std::lock_guard lock(g_mutex);
    if (addr >= kVmEnd) { fail("vm_query", "address outside guest address space"); return {}; }
    auto it = g_vm.upper_bound(addr);
    uint64_t start = 0;
    if (it != g_vm.begin()) {
        const VmInfo& block = std::prev(it)->second;
        if (addr < block.addr + block.size) return block;
        start = block.addr + block.size;
    }
    return {start, (it == g_vm.end() ? kVmEnd : it->first) - start, kMemFree, 0};
}

}  // namespace nxrt::mem
#endif
