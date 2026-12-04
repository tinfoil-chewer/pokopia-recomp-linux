// SPDX-License-Identifier: GPL-3.0-or-later
// Thread, event, synchronisation, time and diagnostic SVCs. Semantics from the Switchbrew SVC page; structure of the handlers
// adapted from SuperMarioWonderRecomp runtime/src/kernel.cpp svc_impl (MIT, Copyright (c) 2026 BelmanteGu; see THIRD_PARTY_NOTICES.md).
// Argument registers (AArch64): see include/nxrt/svc.h.
#include <windows.h>

#include <cstring>
#include <string>

#include <cstdio>
#include "nxrt/diag.h"
#include "nxrt/dispatch.h"
#include "nxrt/kernel.h"
#include "nxrt/log.h"
#include "nxrt/runtime.h"
#include "nxrt/memory.h"
#include "nxrt/module.h"
#include "nxrt/svc.h"

namespace nxrt {
namespace {

using namespace kernel;

uint64_t& X(::Ctx* c, int n) { return c->x[n]; }

void svc_get_current_processor_number(::Ctx* c) { X(c, 0) = static_cast<uint32_t>(sched_current_core()); }

void svc_exit_process(::Ctx* c) {
    NXLOG_I("svc", "svcExitProcess from thread %s", current_thread() ? current_thread()->name.c_str() : "?");
    {   // who asked: lr and the x29 frame chain (a game that quits during boot leaves no other trace)
        std::string chain;
        char buf[32];
        std::snprintf(buf, sizeof buf, "lr=0x%llx", static_cast<unsigned long long>(c->x[30]));
        chain += buf;
        uint64_t f = c->x[29];
        for (int i = 0; i < 24 && f && !IsBadReadPtr(reinterpret_cast<const void*>(f), 16); ++i) {
            const uint64_t next = *reinterpret_cast<const uint64_t*>(f), ret = *reinterpret_cast<const uint64_t*>(f + 8);
            std::snprintf(buf, sizeof buf, " <- 0x%llx", static_cast<unsigned long long>(ret));
            if (ret) chain += buf;
            if (next <= f) break;
            f = next;
        }
        NXLOG_I("svc", "svcExitProcess caller chain: %s", chain.c_str());
    }
    NXLOG_I("runtime", "state at svcExitProcess:\n%s", summary().c_str());
    log_flush();
    ExitProcess(0);
}

void svc_set_thread_priority(::Ctx* c) {       // w0 handle, w1 priority
    auto t = handle_as<KThread>(static_cast<uint32_t>(X(c, 0)));
    if (!t) return svc_ret(c, kInvalidHandle);
    if (!thread_set_priority(*t, static_cast<int32_t>(X(c, 1)))) return svc_ret(c, kInvalidPriority);
    svc_ret(c, kOk);
}

void svc_get_thread_core_mask(::Ctx* c) {      // w2 handle -> w1 ideal core, x2 affinity mask
    auto t = handle_as<KThread>(static_cast<uint32_t>(X(c, 2)));
    if (!t) return svc_ret(c, kInvalidHandle);
    X(c, 1) = static_cast<uint32_t>(t->ideal_core);
    X(c, 2) = t->core_mask;
    svc_ret(c, kOk);
}

void svc_arbitrate_lock(::Ctx* c) { svc_ret(c, arbitrate_lock(static_cast<uint32_t>(X(c, 0)), X(c, 1), static_cast<uint32_t>(X(c, 2)))); }
void svc_arbitrate_unlock(::Ctx* c) { svc_ret(c, arbitrate_unlock(X(c, 0))); }
void svc_wait_pwk(::Ctx* c) { svc_ret(c, wait_process_wide_key(X(c, 0), X(c, 1), static_cast<uint32_t>(X(c, 2)), static_cast<int64_t>(X(c, 3)))); }
void svc_signal_pwk(::Ctx* c) { signal_process_wide_key(X(c, 0), static_cast<int32_t>(X(c, 1))); }   // returns void on Horizon: x0 untouched
void svc_wait_for_address(::Ctx* c) { svc_ret(c, wait_for_address(X(c, 0), static_cast<uint32_t>(X(c, 1)), static_cast<int32_t>(X(c, 2)), static_cast<int64_t>(X(c, 3)))); }
void svc_signal_to_address(::Ctx* c) { svc_ret(c, signal_to_address(X(c, 0), static_cast<uint32_t>(X(c, 1)), static_cast<int32_t>(X(c, 2)), static_cast<int32_t>(X(c, 3)))); }
void svc_nop_ok(::Ctx* c) { svc_ret(c, kOk); }
void svc_nop_void(::Ctx*) {}

// svcBreak(reason, arg, size): the guest aborted. Bit 31 of reason = "notification only" (the process continues). Otherwise this is
// fatal: log what the SDK said (an nn::Result for reason 4 with size 4) and raise the guest-break exception so the crash handler
// prints the guest context.
void svc_break(::Ctx* c) {
    uint32_t reason = static_cast<uint32_t>(X(c, 0));
    uint64_t arg = X(c, 1), size = X(c, 2);
    bool notify_only = (reason & 0x80000000u) != 0;
    char extra[96] = "";
    // SDK 20's nn::diag abort passes the Result with reason 0 (Panic), older SDKs with reason 4: any 4-byte argument is shown.
    if (size == 4 && arg && mem::is_mapped(arg, 4)) {
        uint32_t r = *reinterpret_cast<uint32_t*>(arg);
        snprintf(extra, sizeof extra, " (4-byte argument 0x%x: as a Result module %u, description %u)", r, r & 0x1FF, (r >> 9) & 0x1FFF);
    }
    NXLOG_E("svc", "svcBreak reason 0x%x arg 0x%llx size 0x%llx%s lr=0x%llx in f_%llx", reason, (unsigned long long)arg, (unsigned long long)size, extra,
            (unsigned long long)X(c, 30), (unsigned long long)c->fn);
    if (notify_only) return;
    NXLOG_I("runtime", "state at svcBreak:\n%s", summary().c_str());
    log_flush();
    RaiseException(0xE0000003, EXCEPTION_NONCONTINUABLE, 0, nullptr);
    TerminateProcess(GetCurrentProcess(), 2);
}

void svc_output_debug_string(::Ctx* c) {       // x0 pointer, x1 length
    uint64_t p = X(c, 0), n = X(c, 1);
    if (n > 1024) n = 1024;
    if (n && !mem::is_mapped(p, n)) return svc_ret(c, kInvalidPointer);
    std::string s(reinterpret_cast<const char*>(p), static_cast<size_t>(n));
    while (!s.empty() && (s.back() == '\n' || s.back() == '\r' || s.back() == '\0')) s.pop_back();
    NXLOG_I("guest", "%s", s.c_str());
    svc_ret(c, kOk);
}

void svc_return_from_exception(::Ctx* c) {
    NXLOG_E("svc", "svcReturnFromException(0x%llx): guest exception handlers are not supported", (unsigned long long)X(c, 0));
    log_flush();
    RaiseException(0xE0000003, EXCEPTION_NONCONTINUABLE, 0, nullptr);
}

}  // namespace

void svc_register_thread_group() {
    svc_register(0x07, svc_exit_process);
    svc_register_thread_core_group();
    svc_register_thread_sleep_group();
    svc_register_thread_query_group();
    svc_register(0x0D, svc_set_thread_priority);
    svc_register(0x0E, svc_get_thread_core_mask);
    svc_register(0x10, svc_get_current_processor_number);
    svc_register_sync_group();
    svc_register(0x1A, svc_arbitrate_lock);
    svc_register(0x1B, svc_arbitrate_unlock);
    svc_register(0x1C, svc_wait_pwk);
    svc_register(0x1D, svc_signal_pwk);
    svc_register(0x26, svc_break);
    svc_register(0x27, svc_output_debug_string);
    svc_register(0x28, svc_return_from_exception);
    svc_register(0x32, svc_nop_ok);          // SetThreadActivity: threads run until they exit
    svc_register(0x34, svc_wait_for_address);
    svc_register(0x35, svc_signal_to_address);
    svc_register(0x36, svc_nop_void);        // SynchronizePreemptionState
}

}  // namespace nxrt
