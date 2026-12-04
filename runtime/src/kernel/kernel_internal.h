// SPDX-License-Identifier: GPL-3.0-or-later
// Internal to src/kernel: state shared by thread.cpp, kernel_sync.cpp and svc_thread.cpp.
#pragma once
#include "host_sync.h"
#include "nxrt/kernel.h"

namespace nxrt::kernel::detail {

#ifdef _WIN32
static_assert(sizeof(CONDITION_VARIABLE) == sizeof(void*), "KThread::cv_storage holds one CONDITION_VARIABLE");
inline CONDITION_VARIABLE* thread_cv(KThread& t) { return reinterpret_cast<CONDITION_VARIABLE*>(&t.cv_storage[0]); }
#endif
inline void wake_cv(KThread& t) {
#ifdef _WIN32
    WakeConditionVariable(thread_cv(t));
#else
    {
        std::lock_guard lock(t.host_wait_mutex);
        t.host_wake_generation.fetch_add(1, std::memory_order_release);
    }
    t.host_cv.notify_one();
#endif
}

void sync_reset();                       // forget every wait queue (kernel_sync.cpp)
void thread_mark_exited(KThread& t);     // marks exited under the kernel lock and wakes WaitSynchronization waiters (kernel_sync.cpp)
extern HostLock g_k;                     // the "kernel lock": wait queues and wait state of every thread
// Called with g_k held. Relative timeout or absolute monotonic deadline; negative means forever.
bool block_on_wake(KThread& t, int64_t timeout_ns);
bool block_until_wake(KThread& t, int64_t deadline_ns);
void wake_thread(KThread& t, uint32_t result = 0);   // g_k held
#ifndef _WIN32
uint32_t arbitrate_lock_user(uint32_t owner, uint64_t address, uint32_t tag);
uint32_t arbitrate_unlock_user(uint64_t address);
uint32_t wait_process_key_user(uint64_t address, uint64_t key, uint32_t tag, int64_t timeout_ns);
void signal_process_key_user(uint64_t key, int32_t count);
uint32_t wait_for_address_user(uint64_t address, uint32_t type, int32_t value, int64_t timeout_ns);
uint32_t signal_to_address_user(uint64_t address, uint32_t type, int32_t value, int32_t count);
void mutex_thread_exited_locked(KThread& thread);
void mutex_reset_locked();
void mutex_report_locked(std::string& report);
#endif
// The set_blocked_hook function when the calling thread is the one it names, else null (kernel_sync.cpp).
void (*blocked_hook_here())();

}  // namespace nxrt::kernel::detail
