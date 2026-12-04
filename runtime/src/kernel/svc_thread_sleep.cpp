// SPDX-License-Identifier: GPL-3.0-or-later
// SleepThread extracted from svc_thread.cpp; semantics from Switchbrew and
// SuperMarioWonderRecomp (MIT, see THIRD_PARTY_NOTICES.md).
#include "nxrt/kernel.h"
#include "nxrt/svc.h"

namespace nxrt {
namespace {
void svc_sleep_thread(::Ctx* c) {
    const int64_t ns = static_cast<int64_t>(c->x[0]);
    if (ns > 0) kernel::sleep_ns(ns);
    else kernel::yield_host(); // 0, -1, -2 yield variants; void SVC leaves registers untouched
}
}

void svc_register_thread_sleep_group() {
    svc_register(0x0B, svc_sleep_thread);
}
}
