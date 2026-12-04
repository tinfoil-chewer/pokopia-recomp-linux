// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include <cstdint>

namespace nxrt::process_exit {
enum class Reason { HostRequest, Unlocked, Deadline, Guest };
struct Provider {
    // Must immediately terminate only this process, without JNI, guest cleanup or locks.
    void (*terminate)(Reason, void*) = nullptr;
    // Optional best-effort cleanup on a separate worker; never delays termination.
    void (*prepare)(Reason, void*) = nullptr;
    void* user = nullptr;
};

// Install once, before guest execution. The provider and user must outlive the process.
bool install(Provider provider);
uint32_t lock();
uint32_t unlock();
uint32_t request_host_exit();
// A voluntary guest exit bypasses the host-exit lock and never returns when supported.
uint32_t exit_guest();
} // namespace nxrt::process_exit
