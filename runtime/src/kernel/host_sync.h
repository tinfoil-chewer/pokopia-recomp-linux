// SPDX-License-Identifier: GPL-3.0-or-later
// Host primitives for the kernel, not replacements for the guest wait queues.
#pragma once
#include <cstdint>
#ifdef _WIN32
#include <windows.h>
#else
#include <mutex>
#include <sys/syscall.h>
#include <unistd.h>
#endif

namespace nxrt::kernel::detail {

struct HostLock {
#ifdef _WIN32
    SRWLOCK native = SRWLOCK_INIT;
    void lock() { AcquireSRWLockExclusive(&native); }
    void unlock() { ReleaseSRWLockExclusive(&native); }
    bool try_lock() { return TryAcquireSRWLockExclusive(&native) != 0; }
    void lock_shared() { AcquireSRWLockShared(&native); }
    void unlock_shared() { ReleaseSRWLockShared(&native); }
#else
    std::mutex native;
    void lock() { native.lock(); }
    void unlock() { native.unlock(); }
    bool try_lock() { return native.try_lock(); }
    void lock_shared() { lock(); }
    void unlock_shared() { unlock(); }
#endif
};

inline uint32_t host_thread_id() {
#ifdef _WIN32
    return GetCurrentThreadId();
#else
    return static_cast<uint32_t>(syscall(SYS_gettid));
#endif
}

}  // namespace nxrt::kernel::detail
