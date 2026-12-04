// SPDX-License-Identifier: GPL-3.0-or-later
// Guest address space on the host. Guest pointers are host pointers (identity map): the loader reserves each module's
// image at the address it was lifted for; the heap is a view of a pagefile-backed section so that further views (NVN
// memory pools, shared memory, MapMemory aliases) can alias the same physical pages.
// Pattern from smo-recomp (runtime/core/hostrt.c, runtime/os/smo_nn.c) and SuperMarioWonderRecomp (runtime/src/memory.cpp).
// Experimental Android/Linux implementation: src/mem/memory_posix.cpp, selected by android/CMakeLists.txt.
// Its host-page, owned-range and integration restrictions are documented in android/README.md; Windows is unchanged.
#pragma once
#include <cstddef>
#include <cstdint>
#include <utility>
#include <vector>
#ifndef _WIN32
#include <span>
#endif

namespace nxrt::mem {

// ---- fixed windows and default internal-region locations ----
constexpr uint64_t kMainBase = 0x7100000000ull;     // main module image (the game): its lifted address, identity mapped
constexpr uint64_t kRemoteBase = 0x7200000000ull;   // default only; GetInfo uses layout().remote_base
constexpr uint64_t kRemoteSize = 0x100000000ull;   // 4 GiB
constexpr uint64_t kHleBase = 0x7400000000ull;      // placeholder addresses for host functions (never mapped): see dispatch.h
constexpr uint64_t kHleSize = 0x1000000ull;         // 16 bytes per thunk
constexpr uint64_t kSdkBase = 0x7500000000ull;      // sdk / subsdk modules sit at their own bases from here on
constexpr uint64_t kHeapBase = 0x7800000000ull;     // default only; primary view uses layout().heap_base
constexpr uint64_t kHeapMax = 0x300000000ull;       // 12 GiB for the heap view (Switch 2 applications use 8+ GiB)
constexpr uint64_t kAliasBase = 0x6000000000ull;    // default only; views use layout().alias_base
constexpr uint64_t kAliasSize = 0x200000000ull;     // 8 GiB
constexpr uint64_t kStackBase = 0x7C00000000ull;    // default only; consumers must use layout().stack_base
constexpr uint64_t kStackSize = 0x100000000ull;
constexpr uint64_t kKernelBase = 0x7E00000000ull;   // default only; consumers must use layout().kernel_base
constexpr uint64_t kKernelSize = 0x100000000ull;
constexpr uint64_t kPage = 0x1000;
constexpr uint64_t kAllocGranularity = 0x10000;     // views of a section start at multiples of 64 KiB
constexpr uint64_t kGuestVaEnd = 0x8000000000ull;   // exclusive 39-bit guest address-space limit

struct Layout {
    uint64_t stack_base = kStackBase;
    uint64_t kernel_base = kKernelBase;
    uint64_t heap_base = kHeapBase;
    uint64_t alias_base = kAliasBase;
    uint64_t remote_base = kRemoteBase;
    bool contains_managed(uint64_t addr) const {
        return (addr >= stack_base && addr - stack_base < kStackSize) ||
               (addr >= kernel_base && addr - kernel_base < kKernelSize) ||
               (addr >= heap_base && addr - heap_base < kHeapMax) ||
               (addr >= alias_base && addr - alias_base < kAliasSize) ||
               (addr >= remote_base && addr - remote_base < kRemoteSize);
    }
};
// Published only after successful init; immutable until successful shutdown. Uninitialized state returns defaults.
// Windows keeps the defaults. POSIX may select full-sized OS-managed regions; exact application mappings never relocate.
Layout layout();

enum class Prot { None, R, RW, RX, RWX };

struct Config {
    uint64_t heap_reserve = 0;        // 0 = configured default on Windows; experimental Android backend: kHeapMax
    bool reserve_regions = true;      // POSIX: own all full managed windows; Windows: stack/kernel only. False keeps defaults.
};

bool init(const Config& cfg = {});    // idempotent; POSIX reserves full capacities, but creates heap backing only in heap_create
void shutdown();                      // unmaps everything this module created (tests)
bool initialised();

// ---- plain fixed mappings (images, stacks) --------------------------------------------------------------------------
// Reserve address space at exactly `addr`. Returns false when the range is not free.
bool reserve_fixed(uint64_t addr, uint64_t size, const char* tag);
bool release_fixed(uint64_t addr);                           // release a reservation made by reserve_fixed (whole region)
bool commit(uint64_t addr, uint64_t size, Prot p = Prot::RW);   // MEM_COMMIT (inside a reserve_fixed range or a heap view)
bool decommit(uint64_t addr, uint64_t size);
bool protect(uint64_t addr, uint64_t size, Prot p);
uint64_t alloc_kernel(uint64_t size, uint64_t align = kPage);   // committed RW memory from the kernel region (bump allocator)
bool is_mapped(uint64_t addr, uint64_t size);                // every byte of the range is committed and accessible (VirtualQuery)

#ifndef _WIN32
// Validate owned writable pages and copy while excluding protection/unmap changes.
bool copy_to_guest(uint64_t addr, const void* source, uint64_t size);
struct GuestWrite {
    uint64_t addr;
    const void* source;
    uint64_t size;
};
// Validate all destinations before any write, excluding protection/unmap changes throughout.
// Sources must be stable host storage, not borrowed guest pointers. This does not exclude guest CPU writes.
bool copy_to_guest(std::span<const GuestWrite> writes);
bool zero_guest(uint64_t addr, uint64_t size);
// Validate the full owned readable range before touching the destination; no borrow escapes.
bool copy_from_guest(uint64_t addr, void* destination, uint64_t size);
// Short atomic accesses under the owned-page lock; no pointer or mapping borrow escapes.
// Loads require readable pages, stores require writable pages. Failure leaves value/memory unchanged.
bool atomic_load_u32(uint64_t addr, uint32_t& value);
bool atomic_store_u32(uint64_t addr, uint32_t value);
enum class AtomicCompareExchange { Inaccessible, Different, Exchanged };
// Inaccessible leaves expected/memory unchanged; Different returns the observed word in expected.
AtomicCompareExchange atomic_compare_exchange_u32(uint64_t addr, uint32_t& expected, uint32_t desired);
// Process-owned memfd backing, retained until shutdown. The primary is a private
// host address, not guest VA; exact guest views share its pages, never copies.
uint64_t shared_create(uint64_t size);
bool shared_map(uint64_t primary, uint64_t size, uint64_t at, Prot permission);
bool shared_unmap(uint64_t primary, uint64_t size, uint64_t at);
#endif

// ---- heap section ---------------------------------------------------------------------------------------------------
// One sparse backing object with a primary view at layout().heap_base; VA capacity is distinct from resident RAM.
bool heap_create(uint64_t reserve_bytes);       // 0 = use the configured size; a second call is ignored
bool heap_exists();
uint64_t heap_reserved();                       // section size
bool heap_commit(uint64_t offset, uint64_t size);     // commit [layout().heap_base+offset, +size) (page granularity)
bool heap_decommit(uint64_t offset, uint64_t size);
uint64_t heap_committed();                      // bytes committed through heap_commit minus heap_decommit
// Another view of section pages [offset, offset+size). offset and size must be multiples of kAllocGranularity.
// `at` == 0 picks a free range in the alias region. Returns the guest(=host) address or 0. The pages must be committed
// (in the section) before they are touched through any view.
uint64_t heap_alias(uint64_t offset, uint64_t size, uint64_t at = 0, Prot p = Prot::RW);
bool heap_alias_unmap(uint64_t view_addr);      // unmap a view returned by heap_alias
// A view of section pages [offset, offset+size) at an address the system picks, outside the guest-visible alias region (the guest never sees it).
// offset must be a multiple of kAllocGranularity. The GPU import of a pool goes through such a view: the driver walks the whole mapping that
// contains the imported range, so importing 64 KB of the multi-gigabyte primary view cost tens of milliseconds, a small view costs 0.05 ms (S18).
void* heap_private_view(uint64_t offset, uint64_t size);
bool heap_private_view_unmap(void* view);
size_t heap_alias_count();
// (section offset, size) of every alias view made by heap_alias (the write tracker bans those pages, nxrt/write_watch.h).
void heap_alias_ranges(std::vector<std::pair<uint64_t, uint64_t>>& out);
// Section offset of an address inside the primary view or an alias view made by heap_alias; false when it is neither.
bool heap_offset_of(uint64_t addr, uint64_t* offset);

// ---- Horizon-style memory map for svcQueryMemory --------------------------------------------------------------------
enum MemState : uint32_t {
    kMemFree = 0x00, kMemIo = 0x01, kMemStatic = 0x02, kMemCode = 0x03, kMemCodeData = 0x04, kMemHeap = 0x05,
    kMemShared = 0x06, kMemStack = 0x0B, kMemThreadLocal = 0x0C, kMemTransfer = 0x0D, kMemAlias = 0x0E,
    kMemInaccessible = 0x10,
};
struct VmInfo {
    uint64_t addr = 0, size = 0;
    uint32_t state = kMemFree, perm = 0;
};
void vm_set(uint64_t addr, uint64_t size, uint32_t state, uint32_t perm);   // perm: bit0 R, bit1 W, bit2 X
VmInfo vm_query(uint64_t addr);                 // the block containing addr, or the free gap around it

}  // namespace nxrt::mem
