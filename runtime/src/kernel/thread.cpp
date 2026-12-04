// SPDX-License-Identifier: GPL-3.0-or-later
// Guest threads: one host thread per guest thread, a TLS region per thread (TPIDRRO_EL0) and a static TLS block (TPIDR_EL0).
// Pattern from SuperMarioWonderRecomp runtime/src/kernel.cpp new_thread / thread_main (MIT, Copyright (c) 2026 BelmanteGu) and
// smo-recomp runtime/os/os_threads.c (thread start with console core model).
#ifdef _WIN32
#include <windows.h>
#else
#include <pthread.h>
#include <sched.h>
#include <cerrno>
#include <chrono>
#include <condition_variable>
#include <limits>
#include <mutex>
#endif

#include <algorithm>
#include <atomic>
#include <cstring>
#include <functional>

#include "kernel_internal.h"
#include "nxrt/game.h"
#include "nxrt/config.h"
#include "nxrt/diag.h"
#include "nxrt/dispatch.h"
#include "nxrt/gauge.h"
#include "nxrt/kernel.h"
#include "nxrt/lifecycle.h"
#include "nxrt/log.h"
#include "nxrt/memory.h"
#include "nxrt/module.h"

namespace nxrt::kernel {
namespace {

detail::HostLock g_list_lock;
std::vector<std::shared_ptr<KThread>> g_all;
std::atomic<uint64_t> g_next_id{0x50};
thread_local KThread* t_self = nullptr;
thread_local std::shared_ptr<KThread> t_keepalive;   // released explicitly before ExitThread (which skips destructors)

#ifndef _WIN32
struct PosixThread {
    pthread_t thread{};
    std::mutex mutex;
    std::condition_variable completed;
    bool created = false, adopted = false, done = false, joined = false;
    bool start_ready = false, restore_affinity = false;
    uint32_t start_result = kOk;
    cpu_set_t original_affinity{};
    ~PosixThread() {
        if (!created || joined) return;
        const int rc = pthread_equal(thread, pthread_self()) ? pthread_detach(thread) : pthread_join(thread, nullptr);
        if (rc) NXLOG_E("thread", "POSIX worker cleanup failed: %s", std::strerror(rc));
    }
};
// Guest release precedes native TLS destructors, which must still reject joining their own worker.
thread_local PosixThread* t_native_worker = nullptr;

bool affinity_cpus(std::vector<int>& cpus) {
    static std::mutex mutex;
    static std::vector<int> available;
    std::lock_guard lock(mutex);
    if (available.empty()) {
        cpu_set_t allowed;
        if (sched_getaffinity(0, sizeof allowed, &allowed) != 0) {
            NXLOG_E("thread", "sched_getaffinity failed: %s", std::strerror(errno));
            return false;
        }
        for (int cpu = 0; cpu < CPU_SETSIZE; ++cpu)
            if (CPU_ISSET(cpu, &allowed)) available.push_back(cpu);
    }
    if (available.size() < static_cast<size_t>(app_core_count())) {
        NXLOG_E("thread", "console affinity requires %d distinct allowed host CPUs; only %zu available",
                app_core_count(), available.size());
        return false;
    }
    cpus = available;
    return true;
}

bool apply_affinity(KThread& t, uint64_t mask) {
    std::vector<int> cpus;
    if (!affinity_cpus(cpus)) return false;
    cpu_set_t target;
    CPU_ZERO(&target);
    for (int i = 0; i < app_core_count(); ++i)
        if (mask & (1ull << i)) CPU_SET(cpus[i], &target);
    auto* host = static_cast<PosixThread*>(t.host_handle);
    if (host->adopted && !host->restore_affinity) {
        if (sched_getaffinity(static_cast<pid_t>(t.host_tid), sizeof target, &host->original_affinity) != 0) {
            NXLOG_E("thread", "cannot preserve adopted caller affinity: %s", std::strerror(errno));
            return false;
        }
        host->restore_affinity = true;
    }
    if (sched_setaffinity(static_cast<pid_t>(t.host_tid), sizeof target, &target) != 0) {
        NXLOG_E("thread", "sched_setaffinity failed for %s: %s", t.name.c_str(), std::strerror(errno));
        return false;
    }
    return true;
}

struct AdoptedCleanup {
    bool active = false;
    ~AdoptedCleanup() {
        if (active && t_self) {
            NXLOG_E("thread", "adopted host thread exited without main_thread_release; releasing guest ownership");
            main_thread_release();
        }
    }
};
thread_local AdoptedCleanup t_adopted_cleanup;

bool join_posix(KThread& t, uint32_t timeout_ms) {
    PosixThread* host;
    {
        std::lock_guard<detail::HostLock> lock(detail::g_k);
        if (!t.started) return true;
        host = static_cast<PosixThread*>(t.host_handle);
    }
    if (t_self == &t || t_native_worker == host) {
        NXLOG_E("thread", "an active POSIX guest cannot join itself");
        return false;
    }
    std::unique_lock<std::mutex> lock(host->mutex);
    if (host->joined || (host->adopted && host->done)) return true;
    if (timeout_ms == UINT32_MAX)
        host->completed.wait(lock, [&] { return host->done; });
    else if (!host->completed.wait_for(lock, std::chrono::milliseconds(timeout_ms), [&] { return host->done; }))
        return false;
    if (!host->adopted && !host->joined) {
        // Bionic has no pthread_timedjoin_np. The deadline bounds guest work;
        // final native TLS/destructor cleanup must still be drained.
        const int rc = pthread_join(host->thread, nullptr);
        if (rc) {
            NXLOG_E("thread", "pthread_join failed for %s: %s", t.name.c_str(), std::strerror(rc));
            return false;
        }
        host->joined = true;
    }
    return true;
}
#endif

// Removes its gauge when the file's statics are torn down (declared after g_all, so it goes first).
struct GaugeHook {
    const char* name;
    GaugeHook(const char* n, std::function<int64_t()> f) : name(n) { nxrt::gauge_register(n, std::move(f)); }
    ~GaugeHook() { nxrt::gauge_unregister(name); }
};
// Thread objects in the list: live threads plus exited ones that something still refers to (a game handle, a waiter). thread_create drops the
// exited, unreferenced ones, and kernel_reset() drops all of them.
GaugeHook gauge_threads("kernel.threads", [] {
    g_list_lock.lock_shared();
    const int64_t n = static_cast<int64_t>(g_all.size());
    g_list_lock.unlock_shared();
    return n;
});

uint64_t align_up(uint64_t v, uint64_t a) { return (v + a - 1) & ~(a - 1); }

void finish_current(KThread& t) {
#ifndef _WIN32
    const auto boundary = lifecycle::boundary_state();
    if (boundary.depth && !(boundary.depth == 1 && boundary.outer == lifecycle::BoundaryKind::Svc))
        trap("guest thread exit would abandon protected native frames", 0);
#endif
    diag_unregister_thread();
    detail::thread_mark_exited(t);
#ifndef _WIN32
    auto& host = *static_cast<PosixThread*>(t.host_handle);
    if (host.adopted && host.restore_affinity &&
        sched_setaffinity(0, sizeof host.original_affinity, &host.original_affinity) != 0)
        NXLOG_E("thread", "cannot restore adopted caller affinity: %s", std::strerror(errno));
    if (host.adopted) t_adopted_cleanup.active = false;
    log_set_thread_name(nullptr);
    {
        std::lock_guard<std::mutex> lock(host.mutex);
        host.done = true;
    }
    host.completed.notify_all();
    lifecycle::unregister_guest_thread();
#endif
    t_self = nullptr;
}

#ifdef _WIN32
DWORD WINAPI host_thread_main(LPVOID param) {
#else
void* host_thread_main(void* param) {
#endif
    auto* box = static_cast<std::shared_ptr<KThread>*>(param);
    t_keepalive = std::move(*box);
    delete box;
    KThread* t = t_keepalive.get();
#ifndef _WIN32
    // pthread_create may run us before it returns. Wait for the creator to publish
    // the native handle before any guest work or cleanup can observe it.
    {
        auto& host = *static_cast<PosixThread*>(t->host_handle);
        std::lock_guard<std::mutex> ready(host.mutex);
        t->host_tid = detail::host_thread_id();
        if (t->core_mask_requested && !apply_affinity(*t, t->core_mask)) host.start_result = kOutOfResource;
        host.start_ready = true;
        host.completed.notify_all();
    }
    t_native_worker = static_cast<PosixThread*>(t->host_handle);
#endif
    t_self = t;
 #ifndef _WIN32
    if (t_native_worker->start_result != kOk) {
        finish_current(*t);
        t_keepalive.reset();
        return nullptr;
    }
 #endif
    t->host_tid = detail::host_thread_id();
    log_set_thread_name(t->name.c_str());
    diag_register_thread(t->name.c_str(), &t->ctx, t->id);
#ifndef _WIN32
    lifecycle::register_guest_thread();
#endif
    NXLOG_D("thread", "%s (id 0x%llx) starts at 0x%llx, core mask %llx prio %d", t->name.c_str(), (unsigned long long)t->id,
            (unsigned long long)t->entry, (unsigned long long)t->core_mask, t->prio);
    dispatch_call(&t->ctx, t->entry);
    NXLOG_D("thread", "%s returned from its entry function", t->name.c_str());
    finish_current(*t);
    t_keepalive.reset();
    return 0;
}

}  // namespace

// The TLS region (tls) and the static TLS block (tp_block) are not freed here: they come from mem::alloc_kernel, a bump allocator with no free,
// so there is nothing to give back. They cost 0x1000 bytes plus the block (at least 0x1000) per thread ever created, a
// few hundred KiB an hour at the S34 soak rate, against the 4 GiB kernel region.
KThread::~KThread() {
#ifdef _WIN32
    if (host_handle) CloseHandle(static_cast<HANDLE>(host_handle));
#else
    delete static_cast<PosixThread*>(host_handle);
#endif
}

KThread* current_thread() { return t_self; }
::Ctx* current_ctx() { return t_self ? &t_self->ctx : nullptr; }

uint32_t thread_create(const ThreadParams& p) {
    auto t = std::make_shared<KThread>();
    t->self = t;
    t->id = g_next_id++;
    t->name = p.name.empty() ? "guest-" + std::to_string(t->id) : p.name;
    t->entry = p.entry;
    t->arg = p.arg;
    t->stack_top = p.stack_top;
    t->prio = p.prio;
    int core = p.core == -2 ? 0 : p.core;
    const int top = app_core_count() - 1;
    t->ideal_core = core > top ? top : core;             // Switch 1: the fourth (system) core maps onto core 2
    t->core_mask = 1ull << (t->ideal_core < 0 ? 0 : t->ideal_core);

    // TLS region (read through TPIDRRO_EL0) and the static TLS block (TPIDR_EL0). The nn::os convention keeps the thread pointer at
    // TLS +0x1F0. The block holds the 16-byte TCB, then the initial TLS image of the first module that has a PT_TLS segment.
    const TlsInfo& tpl = module_tls_template();
    const uint64_t block_size = align_up(0x1000 > tpl.tp_offset + tpl.mem_size + 0x100 ? 0x1000 : tpl.tp_offset + tpl.mem_size + 0x100, 0x1000);
    t->tls = mem::alloc_kernel(0x1000);
    t->tp_block = mem::alloc_kernel(block_size);
    if (!t->tls || !t->tp_block) {
        NXLOG_E("thread", "out of kernel memory for the TLS of a new thread");
        return 0;
    }
    if (tpl.file_size) std::memcpy(reinterpret_cast<void*>(t->tp_block + tpl.tp_offset), reinterpret_cast<const void*>(tpl.init_addr), static_cast<size_t>(tpl.file_size));
    *reinterpret_cast<uint64_t*>(t->tls + 0x1F0) = t->tp_block;

    std::memset(&t->ctx, 0, sizeof t->ctx);
    t->ctx.ex_addr = ~0ull;
    t->ctx.x[0] = p.arg;
    t->ctx.x[31] = p.stack_top;
    t->ctx.tpidr = t->tp_block;
    t->ctx.tpidrro = t->tls;
    t->handle = handle_add(t);
    if (!t->handle) {
        NXLOG_E("thread", "handle table full");
        return 0;
    }
    g_list_lock.lock();
    // Thread objects of threads that have exited and that nothing else refers to (the game closed the handle, the host thread dropped its
    // own reference) leave the list. Without this the list grew by every thread the game ever made (S34 soak: 60 an hour).
    g_all.erase(std::remove_if(g_all.begin(), g_all.end(), [](const std::shared_ptr<KThread>& o) { return o->exited && o.use_count() == 1; }), g_all.end());
    g_all.push_back(t);
    g_list_lock.unlock();
    return t->handle;
}

uint32_t thread_start(uint32_t handle) {
    auto t = handle_as<KThread>(handle);
    if (!t) return kInvalidHandle;
#ifdef _WIN32
    {
        detail::g_k.lock();
        const bool already = t->started;
        t->started = true;
        detail::g_k.unlock();
        if (already) return kInvalidState;
    }
    SIZE_T stack = 0;
    int64_t mb = config_get_int("threads", "host_stack_mb", 64);
    stack = static_cast<SIZE_T>((mb < 1 ? 64 : mb) << 20);
    auto* box = new std::shared_ptr<KThread>(t);
    DWORD tid = 0;
    HANDLE h = CreateThread(nullptr, stack, host_thread_main, box, CREATE_SUSPENDED | STACK_SIZE_PARAM_IS_A_RESERVATION, &tid);
    if (!h) {
        NXLOG_E("thread", "CreateThread failed for %s (error %lu)", t->name.c_str(), GetLastError());
        delete box;
        t->started = false;
        return kOutOfResource;
    }
    t->host_handle = h;
    t->host_tid = tid;
    sched_apply(*t);
    ResumeThread(h);
    return kOk;
#else
    std::lock_guard<detail::HostLock> kernel_lock(detail::g_k);
    if (t->started) return kInvalidState;
    const int64_t mb = config_get_int("threads", "host_stack_mb", 64);
    const uint64_t size_mb = static_cast<uint64_t>(mb < 1 ? 64 : mb);
    if (size_mb > std::numeric_limits<size_t>::max() / (1u << 20)) {
        NXLOG_E("thread", "host stack size is too large for %s", t->name.c_str());
        return kOutOfResource;
    }
    pthread_attr_t attr;
    int rc = pthread_attr_init(&attr);
    if (rc) {
        NXLOG_E("thread", "pthread_attr_init failed: %s", std::strerror(rc));
        return kOutOfResource;
    }
    rc = pthread_attr_setstacksize(&attr, static_cast<size_t>(size_mb) << 20);
    if (rc) {
        pthread_attr_destroy(&attr);
        NXLOG_E("thread", "pthread_attr_setstacksize failed: %s", std::strerror(rc));
        return kOutOfResource;
    }
    auto host = std::make_unique<PosixThread>();
    auto box = std::make_unique<std::shared_ptr<KThread>>(t);
    std::unique_lock<std::mutex> ready(host->mutex);
    t->host_handle = host.get();
    rc = pthread_create(&host->thread, &attr, host_thread_main, box.get());
    pthread_attr_destroy(&attr);
    if (rc) {
        t->host_handle = nullptr;
        NXLOG_E("thread", "pthread_create failed for %s: %s", t->name.c_str(), std::strerror(rc));
        return kOutOfResource;
    }
    host->created = true;
    t->started = true;
    box.release();   // the worker owns the keepalive box from here
    host.release();  // KThread owns the native state
    auto* native = static_cast<PosixThread*>(t->host_handle);
    native->completed.wait(ready, [&] { return native->start_ready; });
    NXLOG_W("thread", "POSIX worker %s: explicit affinity %s; console priority remains unsupported",
            t->name.c_str(), t->core_mask_requested ? (native->start_result == kOk ? "applied" : "failed") : "not requested");
    return native->start_result;
#endif
}

void thread_exit() {
    KThread* t = t_self;
    if (t) {
        NXLOG_D("thread", "%s exits (svcExitThread)", t->name.c_str());
        finish_current(*t);
        t_keepalive.reset();     // the object may die here: t must not be touched again
    }
#ifdef _WIN32
    ExitThread(0);
#else
    pthread_exit(nullptr);
#endif
    for (;;) {}
}

uint32_t main_thread_adopt(uint64_t stack_size, const char* name) {
#ifdef _WIN32
    ThreadParams p;
    p.name = name ? name : "main";
    p.prio = 44;
    p.core = 0;
    const uint64_t stack = mem::alloc_kernel(stack_size, mem::kAllocGranularity);
    if (!stack) return 0;
    mem::vm_set(stack, stack_size, mem::kMemStack, 3);
    p.stack_top = stack + stack_size;
    uint32_t h = thread_create(p);
    if (!h) return 0;
    auto t = handle_as<KThread>(h);
    HANDLE real = nullptr;
    DuplicateHandle(GetCurrentProcess(), GetCurrentThread(), GetCurrentProcess(), &real, THREAD_ALL_ACCESS, FALSE, 0);
    t->host_handle = real;
    t->host_tid = GetCurrentThreadId();
    t->started = true;
    t_self = t.get();
    log_set_thread_name(t->name.c_str());
    diag_register_thread(t->name.c_str(), &t->ctx, t->id);
    sched_apply(*t);
    NXLOG_I("thread", "host thread %lu is now the guest main thread (stack 0x%llx..0x%llx)", GetCurrentThreadId(), (unsigned long long)stack, (unsigned long long)p.stack_top);
    return h;
#else
    if (t_self || t_keepalive) {
        NXLOG_E("thread", "main_thread_adopt requires a host caller with no active guest context");
        return 0;
    }
    if (!stack_size || stack_size % mem::kPage || stack_size > mem::kKernelSize) {
        NXLOG_E("thread", "main_thread_adopt requires a nonzero page-aligned stack within the kernel region");
        return 0;
    }
    ThreadParams p;
    p.name = name ? name : "main";
    const uint64_t stack = mem::alloc_kernel(stack_size, mem::kAllocGranularity);
    if (!stack) return 0;
    mem::vm_set(stack, stack_size, mem::kMemStack, 3);
    p.stack_top = stack + stack_size;
    const uint32_t h = thread_create(p);
    if (!h) return 0;
    auto t = handle_as<KThread>(h);
    auto host = std::make_unique<PosixThread>();
    host->thread = pthread_self();
    host->adopted = true;
    t->host_handle = host.release();
    t->host_tid = detail::host_thread_id();
    { std::lock_guard<detail::HostLock> lock(detail::g_k); t->started = true; }
    t_keepalive = t;
    t_adopted_cleanup.active = true;   // constructed after the keepalive; destroyed before it
    t_self = t.get();
    log_set_thread_name(t->name.c_str());
    diag_register_thread(t->name.c_str(), &t->ctx, t->id);
    NXLOG_W("thread", "adopted caller %u as guest main; host scheduling/affinity unchanged", t->host_tid);
    lifecycle::register_guest_thread();
    return h;
#endif
}

void main_thread_release() {
#ifdef _WIN32
    if (KThread* t = t_self) finish_current(*t);
#else
    if (!t_self || !static_cast<PosixThread*>(t_self->host_handle)->adopted) {
        NXLOG_E("thread", "main_thread_release requires the adopting host caller");
        return;
    }
    auto owner = std::move(t_keepalive);
    finish_current(*owner);
#endif
}

std::vector<std::shared_ptr<KThread>> threads() {
    g_list_lock.lock_shared();
    auto v = g_all;
    g_list_lock.unlock_shared();
    return v;
}

bool thread_join(uint32_t handle, uint32_t timeout_ms) {
    auto t = handle_as<KThread>(handle);
#ifdef _WIN32
    if (!t || !t->started) return true;
    HANDLE h = static_cast<HANDLE>(t->host_handle);
    if (!h) return true;
    return WaitForSingleObject(h, timeout_ms) == WAIT_OBJECT_0;
#else
    return !t || join_posix(*t, timeout_ms);
#endif
}

uint64_t thread_count_running() {
    uint64_t n = 0;
    for (auto& t : threads()) n += t->started && !t->exited;
    return n;
}

bool thread_set_priority(KThread& t, int hos_prio) {
    if (hos_prio < 0 || hos_prio > 63) return false;
#ifdef _WIN32
    t.prio = hos_prio;
    sched_apply(t);
    return true;
#else
    (void)t;
    NXLOG_E("thread", "console priority changes are not implemented by the POSIX backend");
    return false;
#endif
}

// Application cores: 3 on Switch 1 (cores 0..2), 6 on Switch 2 (cores 0..5, the game's NPDM ThreadInfo).
int app_core_count() { return game::info().platform == game::Platform::Switch2 ? 6 : 3; }

bool thread_set_core_mask(KThread& t, int ideal, uint64_t mask) {
    const int n = app_core_count();
    uint64_t usable = mask & ((1ull << n) - 1);
    if (n == 3 && (mask & 8)) usable |= 4;   // Switch 1: the system core maps onto core 2
    if (!usable) return false;
    if (ideal == -2) ideal = 0;
    if (ideal == -1) {                                 // IdealCoreDontCare: the first core of the mask
        ideal = 0;
        for (int k = 0; k < n; k++)
            if (usable >> k & 1) { ideal = k; break; }
    }
    if (ideal >= 0) {
        if (ideal > n - 1) ideal = n - 1;
        if (!(usable >> ideal & 1)) {                 // ideal core outside the mask: take the first core of the mask
            for (int k = 0; k < n; k++)
                if (usable >> k & 1) { ideal = k; break; }
        }
    }
#ifdef _WIN32
    if (ideal >= 0) t.ideal_core = ideal;
    t.core_mask = usable;
    sched_apply(t);
    return true;
#else
    std::lock_guard<detail::HostLock> lock(detail::g_k);
    std::vector<int> cpus;
    if (!affinity_cpus(cpus)) return false;
    if (t.started && (t.exited || !apply_affinity(t, usable))) return false;
    if (ideal >= 0) t.ideal_core = ideal;
    t.core_mask = usable;
    t.core_mask_requested = true;
    return true;
#endif
}

void kernel_reset() {
#ifndef _WIN32
    if (t_self) {
        NXLOG_E("thread", "kernel_reset cannot run on an active POSIX guest worker");
        return;
    }
#endif
    std::vector<std::shared_ptr<KThread>> all = threads();
    for (auto& t : all) {
#ifdef _WIN32
        if (t.get() == t_self || !t->started || t->exited || !t->host_handle) continue;
        if (WaitForSingleObject(static_cast<HANDLE>(t->host_handle), 5000) != WAIT_OBJECT_0)
            NXLOG_E("thread", "kernel_reset: %s is still running after 5 s", t->name.c_str());
#else
        if (!join_posix(*t, 5000)) {
            NXLOG_E("thread", "kernel_reset: %s is still running; kernel state was not cleared", t->name.c_str());
            return;
        }
#endif
    }
    g_list_lock.lock();
    g_all.clear();
    g_list_lock.unlock();
    handles_reset();
    detail::sync_reset();
}

}  // namespace nxrt::kernel
