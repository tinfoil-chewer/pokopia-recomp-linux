// SPDX-License-Identifier: GPL-3.0-or-later
#ifndef _WIN32
#include <algorithm>
#include <cstdio>
#include <memory>
#include <mutex>
#include <new>
#include <limits>
#include <vector>

#include "kernel_internal.h"
#include "nxrt/log.h"
#include "nxrt/memory.h"

namespace nxrt::kernel::detail {
namespace {
struct Waiter {
    std::shared_ptr<KThread> thread, owner;
    uint64_t address;
    uint32_t tag;
    bool queued = false;
    uint64_t key = 0, order = 0;
    int queued_priority = 64;
    bool on_key = false;
};
std::vector<Waiter*> waiters;
std::vector<Waiter*> condition_waiters;
uint64_t next_order = 0;

void reset_priority(KThread* thread) {
    if (thread) thread->inherited_prio.store(64, std::memory_order_relaxed);
}

void update_priorities(KThread* previous_owner = nullptr, KThread* previous_waiter = nullptr) {
    reset_priority(previous_owner);
    reset_priority(previous_waiter);
    for (auto* waiter : waiters) {
        reset_priority(waiter->thread.get());
        reset_priority(waiter->owner.get());
    }
    // At most one edge per waiter; repeated relaxation also handles donation chains.
    for (size_t pass = 0; pass <= waiters.size(); ++pass) {
        bool changed = false;
        for (auto* waiter : waiters) {
            const int priority = waiter->thread->effective_priority();
            if (priority < waiter->owner->effective_priority()) {
                waiter->owner->inherited_prio.store(priority, std::memory_order_relaxed);
                changed = true;
            }
        }
        if (!changed) break;
    }
    for (const auto* queue : {&waiters, &condition_waiters})
        for (auto* waiter : *queue) {
            const int priority = waiter->thread->effective_priority();
            if (priority != waiter->queued_priority) {
                waiter->queued_priority = priority;
                waiter->order = ++next_order;
            }
        }
}

void unlink(Waiter& waiter) {
    waiters.erase(std::remove(waiters.begin(), waiters.end(), &waiter), waiters.end());
    waiter.queued = false;
}

void unlink_key(Waiter& waiter) {
    condition_waiters.erase(std::remove(condition_waiters.begin(), condition_waiters.end(), &waiter),
                            condition_waiters.end());
    waiter.on_key = false;
}

bool before(const Waiter& a, const Waiter& b) {
    const int first = a.thread->effective_priority(), second = b.thread->effective_priority();
    return first < second || (first == second && a.order < b.order);
}

Waiter* transfer_mutex(KThread& owner, uint64_t address) {
    Waiter* next = nullptr;
    for (auto* waiter : waiters)
        if (waiter->owner.get() == &owner && waiter->address == address &&
            (!next || before(*waiter, *next))) next = waiter;
    if (!next) return nullptr;
    unlink(*next);
    for (auto* waiter : waiters)
        if (waiter->owner.get() == &owner && waiter->address == address) waiter->owner = next->thread;
    update_priorities(&owner, next->thread.get());
    return next;
}

uint32_t handover_word(const Waiter* next) {
    if (!next) return 0;
    const bool more = std::any_of(waiters.begin(), waiters.end(), [&](const Waiter* waiter) {
        return waiter->owner == next->thread && waiter->address == next->address;
    });
    return next->tag | (more ? kHandleWaitMask : 0);
}

uint32_t refused(const char* operation, uint32_t result, const char* reason) {
    NXLOG_W("kernel", "%s: %s", operation, reason);
    return result;
}

uint32_t check_address(const char* operation, uint64_t address, uint32_t range_result = kInvalidMemoryState) {
    if (address >= mem::kGuestVaEnd)
        return refused(operation, range_result, "address outside the guest user range");
    if (address & 3)
        return refused(operation, kInvalidAddress, "unaligned guest mutex");
    return kOk;
}

struct Registration {
    Waiter& waiter;
    ~Registration() {
        if (waiter.on_key) unlink_key(waiter);
        if (waiter.queued) {
            unlink(waiter);
            update_priorities(waiter.owner.get(), waiter.thread.get());
        }
    }
};

int64_t condition_deadline(int64_t timeout_ns) {
    if (timeout_ns <= 0) return timeout_ns;
    constexpr uint64_t billion = 1000000000;
    const uint64_t hz = tick_hz();
    const auto ticks = static_cast<__uint128_t>(timeout_ns) * hz / billion;
    const auto maximum = static_cast<__uint128_t>(std::numeric_limits<int64_t>::max());
    const auto deadline = ticks ? std::min(maximum, system_tick() + ticks + 2) : maximum;
    const auto ns = (deadline * billion + hz - 1) / hz;
    return static_cast<int64_t>(std::min(ns, maximum));
}

void key_hint(uint64_t key, uint32_t value) {
    // Horizon treats this userspace fast-path hint as advisory, including write faults.
    if (!mem::atomic_store_u32(key, value))
        NXLOG_W("kernel", "process-key hint write inaccessible; ignored by the protocol");
}
}

uint32_t arbitrate_lock_user(uint32_t owner_handle, uint64_t address, uint32_t tag) {
    if (const auto result = check_address("ArbitrateLock", address)) return result;
    auto* current = current_thread();
    auto me = current ? current->self.lock() : nullptr;
    std::shared_ptr<KThread> owner, final_owner;
    if (!me) return refused("ArbitrateLock", kInvalidState, "no current guest thread");
    std::lock_guard lock(g_k);
    uint32_t word = 0;
    if (!mem::atomic_load_u32(address, word))
        return refused("ArbitrateLock", kInvalidMemoryState, "guest mutex is not readable");
    if (word != (owner_handle | kHandleWaitMask)) return kOk;
    if (owner_handle == kPseudoCurrentThread || owner_handle == kPseudoCurrentProcess)
        return refused("ArbitrateLock", kInvalidHandle, "pseudo owner handle");
    owner = handle_as<KThread>(owner_handle);
    if (!owner) return refused("ArbitrateLock", kInvalidHandle, "owner is not a real thread handle");
    if (owner->exited)
        return refused("ArbitrateLock", kInvalidState, "owner has already exited");
    Waiter waiter{me, owner, address, tag};
    Registration registration{waiter};
    try {
        waiters.push_back(&waiter);
    } catch (const std::bad_alloc&) {
        return refused("ArbitrateLock", kOutOfMemory, "waiter allocation failed");
    }
    waiter.queued = true;
    waiter.order = ++next_order;
    waiter.queued_priority = me->effective_priority();
    me->wake = false;
    me->wait_mutex = address;
    me->wait_tag = tag;
    me->wait_result = kOk;
    update_priorities();
    block_on_wake(*me, -1);
    if (waiter.queued) {
        unlink(waiter);
        update_priorities(waiter.owner.get(), me.get());
    }
    final_owner = std::move(waiter.owner); // Release retained owners after the kernel lock.
    me->wait_mutex = 0;
    me->wait_tag = 0;
    return me->wait_result;
}

uint32_t arbitrate_unlock_user(uint64_t address) {
    if (const auto result = check_address("ArbitrateUnlock", address)) return result;
    auto* current = current_thread();
    auto me = current ? current->self.lock() : nullptr;
    if (!me) return refused("ArbitrateUnlock", kInvalidState, "no current guest thread");
    std::lock_guard lock(g_k);
    Waiter* next = transfer_mutex(*me, address);
    const uint32_t result = mem::atomic_store_u32(address, handover_word(next)) ? kOk :
        refused("ArbitrateUnlock", kInvalidMemoryState, "guest mutex is not writable");
    if (next) wake_thread(*next->thread, result);
    return result;
}

uint32_t wait_process_key_user(uint64_t address, uint64_t key, uint32_t tag, int64_t timeout_ns) {
    if (const auto result = check_address("WaitProcessWideKeyAtomic", address, kInvalidPointer)) return result;
    key &= ~uint64_t{3};
    const int64_t deadline = condition_deadline(timeout_ns);
    auto* current = current_thread();
    auto me = current ? current->self.lock() : nullptr;
    std::shared_ptr<KThread> final_owner;
    if (!me) return refused("WaitProcessWideKeyAtomic", kInvalidState, "no current guest thread");
    std::lock_guard lock(g_k);
    Waiter waiter{me, {}, address, tag};
    waiter.key = key;
    Registration registration{waiter};
    try {
        condition_waiters.reserve(condition_waiters.size() + 1);
    } catch (const std::bad_alloc&) {
        return refused("WaitProcessWideKeyAtomic", kOutOfMemory, "waiter allocation failed");
    }
    auto* next = transfer_mutex(*me, address);
    const uint32_t word = handover_word(next);
    // Unlike ArbitrateUnlock, this release wakes the next owner successfully before its write.
    if (next) wake_thread(*next->thread);
    key_hint(key, 1);
    if (!mem::atomic_store_u32(address, word))
        return refused("WaitProcessWideKeyAtomic", kInvalidMemoryState, "guest mutex is not writable");
    if (!timeout_ns) return kTimedOut;
    me->wake = false;
    me->wait_mutex = address;
    me->wait_key = key;
    me->wait_tag = tag;
    me->wait_result = kOk;
    condition_waiters.push_back(&waiter);
    waiter.on_key = true;
    waiter.order = ++next_order;
    waiter.queued_priority = me->effective_priority();
    if (!block_until_wake(*me, deadline)) {
        if (waiter.on_key) unlink_key(waiter);
        if (waiter.queued) {
            unlink(waiter);
            update_priorities(waiter.owner.get(), me.get());
        }
        me->wait_result = kTimedOut;
    }
    final_owner = std::move(waiter.owner);
    me->wait_mutex = me->wait_key = 0;
    me->wait_tag = 0;
    return me->wait_result;
}

void signal_process_key_user(uint64_t key, int32_t count) {
    key &= ~uint64_t{3};
    std::lock_guard lock(g_k);
    for (int64_t n = 0; count <= 0 || n < count; ++n) {
        Waiter* next = nullptr;
        for (auto* waiter : condition_waiters)
            if (waiter->key == key && (!next || before(*waiter, *next))) next = waiter;
        if (!next) break;
        unlink_key(*next);
        try {
            waiters.reserve(waiters.size() + 1);
        } catch (const std::bad_alloc&) {
            wake_thread(*next->thread, refused("SignalProcessWideKey", kOutOfMemory, "waiter allocation failed"));
            continue;
        }
        uint32_t old = 0;
        mem::AtomicCompareExchange result;
        do {
            result = mem::atomic_compare_exchange_u32(next->address, old, old ? old | kHandleWaitMask : next->tag);
        } while (result == mem::AtomicCompareExchange::Different);
        if (result == mem::AtomicCompareExchange::Inaccessible) {
            wake_thread(*next->thread, refused("SignalProcessWideKey", kInvalidMemoryState, "guest mutex is not writable"));
        } else if (!old) {
            wake_thread(*next->thread);
        } else {
            const uint32_t owner_handle = old & ~kHandleWaitMask;
            if (owner_handle != kPseudoCurrentThread && owner_handle != kPseudoCurrentProcess)
                next->owner = handle_as<KThread>(owner_handle);
            if (!next->owner || next->owner->exited) {
                wake_thread(*next->thread, refused("SignalProcessWideKey", kInvalidState, "no live real mutex owner"));
            } else {
                waiters.push_back(next);
                next->queued = true;
                next->order = ++next_order;
                next->queued_priority = next->thread->effective_priority();
                update_priorities();
            }
        }
    }
    if (std::none_of(condition_waiters.begin(), condition_waiters.end(),
                     [&](const Waiter* waiter) { return waiter->key == key; })) key_hint(key, 0);
}

void mutex_thread_exited_locked(KThread& thread) {
    for (size_t index = 0; index < condition_waiters.size();) {
        auto* waiter = condition_waiters[index];
        if (waiter->thread.get() == &thread) unlink_key(*waiter);
        else ++index;
    }
    for (size_t index = 0; index < waiters.size();) {
        auto* waiter = waiters[index];
        if (waiter->owner.get() == &thread || waiter->thread.get() == &thread) {
            unlink(*waiter);
            reset_priority(waiter->owner.get());
            if (waiter->thread.get() != &thread) wake_thread(*waiter->thread, kInvalidState);
        } else {
            ++index;
        }
    }
    update_priorities(&thread);
}

void mutex_reset_locked() {
    if (!waiters.empty()) NXLOG_E("kernel", "mutex reset while guest mutex waiters remain");
    for (auto* waiter : waiters) {
        waiter->queued = false;
        reset_priority(waiter->owner.get());
        reset_priority(waiter->thread.get());
        wake_thread(*waiter->thread, kInvalidState);
    }
    waiters.clear();
    if (!condition_waiters.empty()) NXLOG_E("kernel", "mutex reset while process-key waiters remain");
    for (auto* waiter : condition_waiters) {
        waiter->on_key = false;
        reset_priority(waiter->thread.get());
        wake_thread(*waiter->thread, kInvalidState);
    }
    condition_waiters.clear();
    next_order = 0;
}

void mutex_report_locked(std::string& report) {
    char line[256];
    for (auto* waiter : waiters) {
        std::snprintf(line, sizeof line, "  owned mutex        %s (guest %llu) address 0x%llx tag 0x%x owner %llu\n",
                      waiter->thread->name.c_str(), static_cast<unsigned long long>(waiter->thread->id),
                      static_cast<unsigned long long>(waiter->address), waiter->tag,
                      static_cast<unsigned long long>(waiter->owner->id));
        report += line;
    }
    for (auto* waiter : condition_waiters) {
        std::snprintf(line, sizeof line, "  owned process key  %s (guest %llu) key 0x%llx mutex 0x%llx\n",
                      waiter->thread->name.c_str(), static_cast<unsigned long long>(waiter->thread->id),
                      static_cast<unsigned long long>(waiter->key), static_cast<unsigned long long>(waiter->address));
        report += line;
    }
}
}
#endif
