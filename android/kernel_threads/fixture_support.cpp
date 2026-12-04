// SPDX-License-Identifier: GPL-3.0-or-later
// Only this kernel unit fixture uses synthetic SVC adapters. The APK uses the
// production ABI glue and traps unsupported SVCs.
#include "nxrt/diag.h"
#include "nxrt/dispatch.h"
#include "nxrt/kernel.h"
#include "nxrt/memory.h"

extern "C" void guest_svc(Ctx* c, uint32_t number) {
    auto* t = nxrt::kernel::current_thread();
    if (!t || nxrt::kernel::current_ctx() != c || nxrt::diag_thread_ctx() != c ||
        c->tpidr != t->tp_block || c->tpidrro != t->tls ||
        !nxrt::mem::is_mapped(t->tls, 0x1000) ||
        *reinterpret_cast<const uint64_t*>(t->tls + 0x1f0) != t->tp_block ||
        *reinterpret_cast<const uint32_t*>(t->tp_block + 16) != 0x12345678 ||
        *reinterpret_cast<const uint32_t*>(t->tp_block + 20) != 0)
        nxrt::trap("kernel fixture real TLS/context mismatch", c->fn);
    if (number == 0x70) {
        c->x[0] = nxrt::kernel::wait_for_address(c->x[0], 2, 0, 5000000000ll);
        return;
    }
    if (number == 0x71) nxrt::kernel::thread_exit();
    nxrt::trap("unexpected synthetic thread SVC", number);
}
extern "C" void guest_trap(const char* what, uint64_t pc) { nxrt::trap(what, pc); }
extern "C" void guest_unimpl(uint64_t pc, uint32_t, const char* what) { nxrt::trap(what, pc); }
