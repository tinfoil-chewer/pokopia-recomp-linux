// SPDX-License-Identifier: GPL-3.0-or-later
// Shared production thread lifecycle, affinity and wait handlers.
#include "nxrt/kernel.h"
#include "nxrt/log.h"
#include "nxrt/memory.h"
#include "nxrt/module.h"
#include "nxrt/svc.h"

namespace nxrt {
namespace {
using namespace kernel;

void svc_create_thread(::Ctx* c) {
    const int32_t prio = static_cast<int32_t>(c->x[4]), core = static_cast<int32_t>(c->x[5]);
    if (prio < 0 || prio > 63) return svc_ret(c, kInvalidPriority);
    if (core != -2 && (core < 0 || core > 7)) return svc_ret(c, kInvalidCoreId);
    ThreadParams p;
    p.entry = c->x[1];
    p.arg = c->x[2];
    p.stack_top = c->x[3];
    p.prio = prio;
    p.core = core;
    const uint32_t h = thread_create(p);
    if (!h) return svc_ret(c, kOutOfResource);
    NXLOG_D("svc", "CreateThread entry %s prio %d core %d -> handle 0x%x", module_describe(p.entry).c_str(), prio, core, h);
    c->x[1] = h;
    svc_ret(c, kOk);
}

void svc_start_thread(::Ctx* c) { svc_ret(c, thread_start(static_cast<uint32_t>(c->x[0]))); }
void svc_exit_thread(::Ctx*) { thread_exit(); }

void svc_close_handle(::Ctx* c) {
    const uint32_t h = static_cast<uint32_t>(c->x[0]);
    if (h == kPseudoCurrentThread || h == kPseudoCurrentProcess || !handle_get(h)) {
        NXLOG_W("svc", "CloseHandle(0x%x): not a handle (lr=0x%llx)", h, static_cast<unsigned long long>(c->x[30]));
        return svc_ret(c, kInvalidHandle);
    }
    handle_close(h);
    svc_ret(c, kOk);
}

void svc_wait_synchronization(::Ctx* c) {
    int32_t index = -1;
    const uint32_t count = static_cast<uint32_t>(c->x[2]);
    if (count > 0x40) return svc_ret(c, kOutOfRange);
    uint32_t handles[0x40];
    if (count && !mem::is_mapped(c->x[1], count * 4ull)) return svc_ret(c, kInvalidPointer);
    for (uint32_t i = 0; i < count; ++i) handles[i] = *reinterpret_cast<uint32_t*>(c->x[1] + 4 * i);
    const uint32_t rc = wait_synchronization(handles, static_cast<int32_t>(count), static_cast<int64_t>(c->x[3]), &index);
    c->x[1] = static_cast<uint32_t>(index);
    svc_ret(c, rc);
}

void svc_set_thread_core_mask(::Ctx* c) {
    auto t = handle_as<KThread>(static_cast<uint32_t>(c->x[0]));
    auto fail = [&](uint32_t r) {
        NXLOG_W("svc", "SetThreadCoreMask(0x%x, ideal %d, mask 0x%llx) failed: 0x%x",
                static_cast<uint32_t>(c->x[0]), static_cast<int32_t>(c->x[1]),
                static_cast<unsigned long long>(c->x[2]), r);
        return svc_ret(c, r);
    };
    if (!t) return fail(kInvalidHandle);
    int32_t ideal = static_cast<int32_t>(c->x[1]);
    const uint64_t mask = c->x[2];
    if (ideal == -3) {
        if (!mask) return fail(kInvalidCombination);
        ideal = t->ideal_core;
    } else if (ideal != -2 && (ideal < -1 || ideal > 7)) {
        return fail(kInvalidCoreId);
    } else if (!mask) {
        return fail(kInvalidCombination);
    }
    if (!thread_set_core_mask(*t, ideal, mask)) return fail(kInvalidCombination);
    svc_ret(c, kOk);
}
}

void svc_register_thread_core_group() {
    svc_register(0x08, svc_create_thread);
    svc_register(0x09, svc_start_thread);
    svc_register(0x0A, svc_exit_thread);
    svc_register(0x0F, svc_set_thread_core_mask);
    svc_register(0x16, svc_close_handle);
    svc_register(0x18, svc_wait_synchronization);
}
}
