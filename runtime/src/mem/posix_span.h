// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include "nxrt/memory.h"

namespace nxrt::mem::posix {

constexpr uint64_t kAddressLimit = 1ull << 47;

// Keep guest rounding at 4 KiB; never widen a permission change to adjacent host pages.
inline bool page_span(uint64_t addr, uint64_t size, uint64_t host_page, uint64_t& start, uint64_t& end) {
    if (!host_page || (host_page & (host_page - 1)) || host_page < kPage ||
        host_page > kAllocGranularity || kAllocGranularity % host_page ||
        addr >= kAddressLimit || size > kAddressLimit - addr) return false;
    start = addr & ~(kPage - 1);
    if (!size) {
        end = start;
        return true;
    }
    end = (addr + size + kPage - 1) & ~(kPage - 1);
    return start % host_page == 0 && end % host_page == 0;
}

}  // namespace nxrt::mem::posix
