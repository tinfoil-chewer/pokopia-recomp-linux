// SPDX-License-Identifier: GPL-3.0-or-later
// This target never creates regions or protects pages. NVN must use its existing
// untracked always-copy shadows, eager GPU writeback and synchronous texture path.
#include "nxrt/write_watch.h"
#include "nxrt/log.h"

namespace nxrt::mem::ww {

Region* region_create(uint64_t, uint64_t) {
    static const bool reported = [] {
        NXLOG_W("ww", "POSIX fault-based write tracking is unavailable; no pages are armed or guarded");
        return true;
    }();
    (void)reported;
    return nullptr;
}
void region_destroy(Region*) {}
uint64_t region_base(const Region*) { return 0; }
uint64_t region_pages(const Region*) { return 0; }
bool arm(Region*, uint64_t, uint64_t) { return false; }
bool all_valid(const Region*, uint64_t, uint64_t) { return false; }
bool page_valid(const Region*, uint64_t) { return false; }
bool page_banned(const Region*, uint64_t) { return true; }
void invalidate(Region*, uint64_t, uint64_t) {}
void take_written(Region*, std::vector<uint64_t>&) {}
void before_os_write(const void*, uint64_t) {}
void before_os_read(const void*, uint64_t) {}
OsWriteScope::OsWriteScope(const void*, uint64_t) {}
OsWriteScope::~OsWriteScope() = default;
OsReadScope::OsReadScope(const void*, uint64_t) {}
OsReadScope::~OsReadScope() = default;
void forget(uint64_t, uint64_t, bool) {}
void ban_section(uint64_t, uint64_t) {}
void set_guard_handler(GuardHandler handler) {
    if (handler) NXLOG_W("ww", "POSIX read guards unavailable; the NVN eager-writeback fallback remains required");
}
bool guard(Region*, uint64_t, uint64_t) { return false; }
void unguard(Region*, uint64_t, uint64_t) {}
bool all_armed(const Region*, uint64_t, uint64_t) { return false; }
uint64_t guard_faults() { return 0; }
uint64_t faults() { return 0; }
uint64_t fault_waits() { return 0; }
}  // namespace nxrt::mem::ww
