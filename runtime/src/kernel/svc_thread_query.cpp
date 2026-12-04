// SPDX-License-Identifier: GPL-3.0-or-later
// Thread metadata queries shared by the Windows and experimental POSIX cores.
// Handler adapted from SuperMarioWonderRecomp (MIT); see svc_thread.cpp and THIRD_PARTY_NOTICES.md.
#include "nxrt/kernel.h"
#include "nxrt/svc.h"
#ifndef _WIN32
#include "kernel_internal.h"
#endif

namespace nxrt {
namespace {

void svc_get_thread_priority(::Ctx* c) {       // w1 handle -> w1 priority
    auto t = kernel::handle_as<kernel::KThread>(static_cast<uint32_t>(c->x[1]));
    if (!t) return svc_ret(c, kernel::kInvalidHandle);
#ifndef _WIN32
    std::lock_guard lock(kernel::detail::g_k);
#endif
    c->x[1] = static_cast<uint32_t>(t->effective_priority());
    svc_ret(c, kernel::kOk);
}

void svc_get_system_tick(::Ctx* c) { c->x[0] = kernel::system_tick(); }

}  // namespace

void svc_register_thread_query_group() {
    svc_register(0x0C, svc_get_thread_priority);
    svc_register(0x1E, svc_get_system_tick);
}

}  // namespace nxrt
