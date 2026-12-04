// SPDX-License-Identifier: GPL-3.0-or-later
#include <algorithm>
#include <cstdint>

#include "nxrt/log.h"
#include "services_internal.h"

#ifdef _WIN32
#include <windows.h>
#include <bcrypt.h>
#include "nxrt/tt.h"
#pragma comment(lib, "bcrypt")
#else
#include <cerrno>
#include <sys/syscall.h>
#include <unistd.h>
#include "nxrt/memory.h"
#endif

namespace nxrt::services {

void register_csrng_service() {
    add("csrng", [] {
        return make_iface("csrng", [](ipc::Service& service) {
            service.add_cmd(0, "GenerateRandomBytes", [](ipc::Request& req, ipc::Response&) -> uint32_t {
                const ipc::Buffer buffer = req.out_buf(0);
#ifdef _WIN32
                if (tt::deterministic()) {
                    tt::rng_fill(buf_mut(buffer), static_cast<size_t>(buffer.size));
                    return 0;
                }
#else
                if (req.b.empty() && req.c.empty() && req.w.empty()) {
                    NXLOG_W("csrng", "GenerateRandomBytes requires an output buffer");
                    return kernel::kInvalidCombination;
                }
                if (buffer.size && !mem::is_mapped(buffer.addr, buffer.size)) {
                    NXLOG_W("csrng", "GenerateRandomBytes output is not mapped");
                    return kernel::kInvalidAddress;
                }
#endif
                uint64_t offset = 0;
                while (offset < buffer.size) {
#ifdef _WIN32
                    const auto size = static_cast<ULONG>(std::min<uint64_t>(buffer.size - offset, 0x10000000ull));
                    const NTSTATUS result = BCryptGenRandom(nullptr, buf_mut(buffer) + offset, size, BCRYPT_USE_SYSTEM_PREFERRED_RNG);
                    if (!BCRYPT_SUCCESS(result)) {
                        NXLOG_E("csrng", "BCryptGenRandom failed: 0x%lX", static_cast<unsigned long>(result));
                        return res(11, 1);
                    }
                    offset += size;
#else
                    const auto size = static_cast<size_t>(std::min<uint64_t>(buffer.size - offset, 256 * 1024));
                    // The syscall is available on Android API26 kernels without the API28 libc getrandom entrypoint.
                    const long count = syscall(SYS_getrandom, reinterpret_cast<void*>(buffer.addr + offset), size, 0);
                    if (count < 0 && errno == EINTR) continue;
                    if (count <= 0 || static_cast<uint64_t>(count) > size) {
                        NXLOG_E("csrng", "getrandom failed: errno %d", count < 0 ? errno : 0);
                        return res(11, 1);
                    }
                    offset += static_cast<uint64_t>(count);
#endif
                }
                NXLOG_D("csrng", "GenerateRandomBytes: %llu bytes", static_cast<unsigned long long>(buffer.size));
                return 0;
            });
        });
    });
}

}  // namespace nxrt::services
