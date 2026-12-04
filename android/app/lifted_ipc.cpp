// SPDX-License-Identifier: GPL-3.0-or-later
#include "lifted_ipc.h"
#include "lifecycle_fixture.h"
#include "nxrt/diag.h"
#include "nxrt/dispatch.h"
#include "nxrt/hipc.h"
#include "nxrt/kernel.h"
#include "nxrt/lifecycle.h"
#include "nxrt/log.h"
#include "nxrt/memory.h"
#include "nxrt/module.h"
#include "nxrt/nxmodule.h"
#include "nxrt/services.h"
#include "nxrt/svc.h"
#include "data/hipc_vectors.h"
#include "guest_image.h"
#include <bit>
#include <cerrno>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <thread>
#include <unistd.h>

extern "C" const NxModule nxmod_ipc;
extern "C" const uint32_t nxmod_ipc_abi;
extern "C" const uint32_t nxmod_ipc_lifecycle;
static_assert(sizeof(void*) == 8 && std::endian::native == std::endian::little);
namespace {
namespace k = nxrt::kernel;
namespace mem = nxrt::mem;
constexpr uint64_t kSize = 0x10000;
uint64_t gate_address() { return mem::layout().heap_base + 16; }
std::mutex g_run;

void ipc_and_wait(Ctx* c) {
    auto* thread = k::current_thread();
    const auto records = nxrt::diag_threads();
    if (!thread || k::current_ctx() != c || nxrt::diag_thread_ctx() != c ||
        records.size() != 1 || records[0].ctx != c || records[0].guest_tid != thread->id ||
        c->tpidr != thread->tp_block || c->tpidrro != thread->tls ||
        !mem::is_mapped(thread->tls, 0x1000) || !mem::is_mapped(thread->tp_block, 0x1000) ||
        *reinterpret_cast<const uint64_t*>(thread->tls + 0x1f0) != thread->tp_block)
        nxrt::trap("synthetic adopted main TLS/diagnostic registry mismatch", c->fn);
    if (c->x[21] != thread->handle || k::handle_get(k::kPseudoCurrentThread).get() != thread)
        nxrt::trap("synthetic NSO did not receive its real main-thread handle", c->x[21]);
    if (c->x[0] != mem::layout().heap_base || c->x[1] != 4 ||
        k::wait_for_address(gate_address(), 2, 0, 5000000000ll) != k::kOk)
        nxrt::trap("synthetic core bridge arguments or wait failed", c->x[0]);
    ++c->x[3];
    nxrt::hipc::Message decoded;
    std::string err;
    const auto* words = reinterpret_cast<const uint32_t*>(uintptr_t(c->x[0]));
    if (!nxrt::hipc::parse(words, 4, decoded, &err) || decoded.raw.size() != 8) {
        NXLOG_E("synthetic", "HIPC parse failed: %s", err.c_str());
        c->x[0] = 1;
        return;
    }
    c->x[0] = 0;
    c->x[1] = decoded.type;
    std::memcpy(&c->x[2], decoded.raw.data(), 8);
}
}

bool run_lifted_ipc(std::string& report, bool lifecycle, bool automated,
                    const std::string& error_context_directory) {
    std::lock_guard lock(g_run);
    nxrt::LogOptions logging;
    logging.path = "";
    logging.stderr_all = true;
    nxrt::log_init(logging);
    char identity[512];
    char domain[256] = "unavailable";
    if (FILE* f = std::fopen("/proc/self/attr/current", "r")) {
        if (!std::fgets(domain, sizeof domain, f)) std::snprintf(domain, sizeof domain, "unreadable");
        std::fclose(f);
        domain[std::strcspn(domain, "\r\n")] = 0;
        if (char* categories = std::strstr(domain, ":s0:")) categories[3] = 0;
    }
    std::snprintf(identity, sizeof identity, "app page=%ld; SELinux=%s", sysconf(_SC_PAGESIZE), domain);
    NXLOG_I("synthetic", "%s", identity);
    std::string memory_evidence;
    const auto finish = [&](bool ok, const std::string& text) {
        k::kernel_reset();
        if (k::thread_count_running() || k::current_ctx() || nxrt::diag_thread_ctx())
            nxrt::trap("runtime core cleanup still owns a guest context", 0);
        nxrt::modules_unload_all();
        nxrt::hle_clear();
        mem::shutdown();
        if (mem::initialised()) {
            NXLOG_E("synthetic", "memory teardown failed; mappings retained");
            nxrt::log_shutdown();
            report = std::string("FAIL: real memory teardown failed; see runtime log\n") + identity;
            return false;
        }
        nxrt::log_shutdown();
        report = (ok ? "PASS: " : "FAIL: ") + text + "\n" + memory_evidence + identity;
        return ok;
    };
    if (nxmod_ipc_abi != NXRECOMP_ABI_VERSION)
        return finish(false, "generated-code ABI mismatch");
    if (lifecycle && nxmod_ipc_lifecycle != NXRECOMP_LIFECYCLE_VERSION)
        return finish(false, "lifecycle requires generated module checkpoint capability");
    if (!error_context_directory.empty() &&
        !nxrt::services::register_error_context_service(error_context_directory))
        return finish(false, "app-private persistent error-context service initialization failed");
    std::string err;
    auto* module = nxrt::module_load_nso_memory(guest_image, sizeof guest_image,
                                               {"synthetic-core", mem::kMainBase}, &err);
    if (!module) return finish(false, "production NSO decoder/loader: " + err);
    // POSIX exact mapping preserves EEXIST: a host-occupied default already forces the same relocation.
    errno = 0;
    if (!mem::reserve_fixed(mem::kHeapBase, kSize, "synthetic occupied old heap")) {
        if (errno != EEXIST) return finish(false, "synthetic old-heap blocker failed; see runtime log");
        NXLOG_I("synthetic", "old heap default already occupied; existing host mapping retained");
    }
    if (!mem::reserve_fixed(mem::kSdkBase, kSize, "SDK base capacity"))
        return finish(false, "synthetic old-heap blocker or required SDK address unavailable; see runtime log");
    if (!mem::init()) return finish(false, "full-sized managed region selection failed; see runtime log");
    const auto selected = mem::layout();
    if (selected.heap_base == mem::kHeapBase)
        return finish(false, "selected heap did not avoid occupied default");
    char regions[512];
    std::snprintf(regions, sizeof regions,
                  "stack=0x%llx +4 GiB; kernel=0x%llx +4 GiB\n"
                  "heap=0x%llx +12 GiB; alias=0x%llx +8 GiB\n"
                  "remote=0x%llx +4 GiB; guest requests 2 MiB via SetHeapSize\n",
                  static_cast<unsigned long long>(selected.stack_base),
                  static_cast<unsigned long long>(selected.kernel_base),
                  static_cast<unsigned long long>(selected.heap_base),
                  static_cast<unsigned long long>(selected.alias_base),
                  static_cast<unsigned long long>(selected.remote_base));
    memory_evidence = regions;
    NXLOG_I("synthetic", "%s", regions);
    nxrt::svc_init();
    nxrt::svc_reset_counters();
    if (!nxrt::module_link_all() || !module->linked() || module->tls().present() ||
        !nxrt::nxmodule_register(module, &nxmod_ipc, nxmod_ipc_abi, nxmod_ipc_lifecycle).ok() ||
        nxrt::nxmodule_by_name("ipc") != &nxmod_ipc || !nxrt::fn_lookup(module->base()))
        return finish(false, "real NSO linking, lifted registration or entry-zero discovery failed");
    const uint64_t slot = module->find_symbol("bridge_slot");
    const uint64_t bridge = nxrt::hle_register("synthetic:hipc-and-wait", ipc_and_wait);
    if (!slot || !bridge || nxrt::hle_stub_count())
        return finish(false, "synthetic bridge symbol/HLE registration failed");
    *reinterpret_cast<uint64_t*>(slot) = bridge;
    const auto caller = std::this_thread::get_id();
    const uint32_t handle = k::main_thread_adopt(kSize, "synthetic-main");
    if (!handle) return finish(false, "real caller-thread adoption failed");
    auto thread = k::handle_as<k::KThread>(handle);
    Ctx* ctx = k::current_ctx();
    if (!thread || ctx != &thread->ctx || caller != std::this_thread::get_id())
        nxrt::trap("main adoption replaced its host caller/context", handle);
    ctx->x[0] = 0;
    ctx->x[1] = handle;
    ctx->x[30] = 0;
    bool controller_ok = false;
    std::atomic<bool> spin_ready{false}, boot_failed{false};
    bool lifecycle_ok = !lifecycle;
    bool context_ok = error_context_directory.empty();
    std::string context_evidence;
    uint64_t preserved_counter = 0;
    std::string lifecycle_evidence;
    const uint64_t counter = selected.heap_base + 128, stop = selected.heap_base + 136;
    const uint64_t spin = module->find_symbol("lifecycle_spin");
    if (lifecycle && !spin) nxrt::trap("generated lifecycle spin export missing", module->base());
    std::thread controller([&] {
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
        while (k::sync_wait_report().find("WaitForAddress") == std::string::npos) {
            if (thread->exited.load()) return;
            if (std::chrono::steady_clock::now() >= deadline)
                nxrt::trap("adopted guest did not enter the real address wait queue", module->base());
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        if (k::signal_to_address(gate_address(), 1, 0, 1) != k::kOk)
            nxrt::trap("runtime core address signal failed", gate_address());
        if (lifecycle) {
            const auto spin_deadline = std::chrono::steady_clock::now() +
                std::chrono::seconds(error_context_directory.empty() ? 5 : 15);
            while (!spin_ready.load(std::memory_order_acquire) && !boot_failed.load()) {
                if (std::chrono::steady_clock::now() >= spin_deadline)
                    nxrt::trap("generated CPU loop setup timed out", spin);
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
            }
            if (spin_ready.load())
                lifecycle_ok = fixture_lifecycle_cycle(counter, stop, automated, lifecycle_evidence,
                                                        preserved_counter);
            if (automated && lifecycle_ok) {
                fixture_host_state(false, false, false); // queued pause must not strand teardown
                if (nxrt::lifecycle::snapshot().phase != nxrt::lifecycle::Phase::Running) {
                    lifecycle_ok = false;
                    lifecycle_evidence += "; queued pause reclosed teardown gate";
                }
            }
        }
        int32_t index = -1;
        controller_ok = k::wait_synchronization(&handle, 1, 5000000000ll, &index) == k::kOk &&
                        index == 0 && k::thread_join(handle, 5000) && !k::current_ctx();
        if (!controller_ok) nxrt::trap("adopted guest did not release its waitable/context", handle);
    });
    nxrt::dispatch_call(ctx, module->base());
    if (ctx->x[0] == 0x600d && !error_context_directory.empty()) {
        const Ctx boot = *ctx;
        const uint64_t proof = selected.heap_base + 0x1000;
        const uint64_t entry = module->find_symbol("error_context_proof");
        std::memset(reinterpret_cast<void*>(proof), 0, 0x100);
        ctx->x[0] = proof;
        ctx->x[30] = 0;
        if (entry) nxrt::dispatch_call(ctx, entry);
        const auto* words = reinterpret_cast<const uint32_t*>(proof);
        const auto* reused = reinterpret_cast<const uint64_t*>(proof + 128);
        context_ok = entry && ctx->x[0] == 0xec7a &&
            words[0] >= 1 && words[0] <= 511 && words[1] >= 1 && words[1] <= 511 &&
            words[0] != words[1] && words[2] == 2 && words[3] == 2 && words[4] == 2 && words[5] == 4 &&
            reused[0] == 0xeeeeeeeeeeeeeeeeull && reused[1] == 0xeeeeeeeeeeeeeeeeull &&
            nxrt::svc_call_count(0x1f) == 1 && nxrt::svc_call_count(0x21) == 12 &&
            nxrt::svc_call_count(0x16) == 4;
        if (context_ok) {
            context_evidence =
                "ECTX WIRE PASS: descriptors=" + std::to_string(words[0]) + "," + std::to_string(words[1]) +
                "; Complete=2 Commit=2 registrar_closed=2 buffer_reused=4\n"
                "ECTX RESULTS: first.original=0x11223344 currents=0x55667788,0x99aabbcc; "
                "second.original=0x10203040\n"
                "ECTX PAYLOADS: first.initial=4142434445464748494a4b4c4d4e4f50; "
                "second.initial=504f4e4d4c4b4a494847464544434241; "
                "commit1=6162636465666768696a6b6c6d6e6f70; commit2=30313233343536373839414243444546\n"
                "ECTX STORE: " + error_context_directory +
                "; app-private persistent backend; record bytes not read or removed by fixture\n";
            memory_evidence += context_evidence;
            fixture_publish(context_evidence);
        } else {
            context_evidence = "error-context wire proof failed at stage " + std::to_string(ctx->x[19]) +
                "; result=" + std::to_string(ctx->x[0]) + "; descriptors=" +
                std::to_string(words[0]) + "," + std::to_string(words[1]);
        }
        *ctx = boot;
    }
    if (lifecycle && ctx->x[0] == 0x600d && context_ok) {
        *reinterpret_cast<uint64_t*>(counter) = 0;
        __atomic_store_n(reinterpret_cast<uint32_t*>(stop), 0u, __ATOMIC_RELEASE);
        const Ctx boot = *ctx;
        ctx->x[0] = counter;
        ctx->x[1] = stop;
        ctx->x[30] = 0;
        if (automated) fixture_host_state(true, true, true);
        if (fixture_enable_policy()) {
            spin_ready.store(true, std::memory_order_release);
            nxrt::dispatch_call(ctx, spin);
        } else {
            lifecycle_evidence = "production AM rejected instrumented fixture policy";
            boot_failed.store(true);
        }
        *ctx = boot;
    } else {
        boot_failed.store(true);
    }
    k::main_thread_release();
    controller.join();   // the app owns native joins; kernel join waits only for guest release
    if (!controller_ok) {
        char failure[160];
        std::snprintf(failure, sizeof failure, "guest NSO bootstrap failed at stage %llu: result=0x%llx",
                      static_cast<unsigned long long>(thread->ctx.x[19]),
                      static_cast<unsigned long long>(thread->ctx.x[0]));
        thread.reset();
        return finish(false, failure);
    }
    if (!context_ok) {
        thread.reset();
        return finish(false, context_evidence.empty() ? "error-context guest bootstrap failed" : context_evidence);
    }
    if (lifecycle) {
        const uint64_t final_counter = *reinterpret_cast<const uint64_t*>(counter);
        if (!lifecycle_ok || final_counter <= preserved_counter) {
            thread.reset();
            return finish(false, "lifecycle: " + lifecycle_evidence +
                          "; stopped counter=" + std::to_string(final_counter));
        }
        memory_evidence += "LIFECYCLE PASS: generated no-SVC indirect CPU loop; checkpoint capability verified\n" +
            lifecycle_evidence + "; after resume/stopped counter=" + std::to_string(final_counter) +
            "\nreal AM policy + adopted participant; atomic LDAR/release stop; UI never waits for acknowledgement\n";
    }
    const uint64_t alias = mem::heap_alias(0, kSize);
    if (alias != selected.alias_base) {
        thread.reset();
        return finish(false, "real shared alias of guest-created heap failed");
    }
    const uint64_t expected_regions[] = {selected.heap_base, mem::kHeapMax, selected.alias_base, mem::kAliasSize,
        selected.stack_base, mem::kStackSize, selected.remote_base, mem::kRemoteSize, mem::kGuestVaEnd};
    const bool correct = thread->ctx.x[0] == 0x600d && thread->ctx.x[3] == 1 &&
        thread->ctx.x[21] == handle && thread->exited && !k::current_ctx() &&
        !nxrt::diag_thread_ctx() && caller == std::this_thread::get_id() && k::thread_join(handle, 0) &&
        *reinterpret_cast<const uint32_t*>(alias + 24) == 42 &&
        !std::memcmp(reinterpret_cast<const void*>(alias), nxrt_test::kHipcWords_tipc_request, 16) &&
        !std::memcmp(reinterpret_cast<const void*>(alias + 32), expected_regions, sizeof expected_regions) &&
        mem::heap_reserved() == mem::kHeapMax && mem::heap_committed() == 0x200000 &&
        nxrt::svc_current_heap_size() == 0x200000 &&
        nxrt::svc_call_count(1) == 4 && nxrt::svc_call_count(6) == 6 && nxrt::svc_call_count(0x29) == 11 &&
        nxrt::svc_unknown_total() == 1 && nxrt::svc_call_count(0x2c) == 1 &&
        nxrt::hle_calls(bridge) == 1 && nxrt::diag_threads().empty();
    thread.reset();
    if (!correct) return finish(false, "loaded NSO / adopted main / TLS / shared alias / HIPC known-result mismatch");
    memory_evidence += nxrt::svc_summary() + "\n";
    return finish(true, std::string("Android runtime-core synthetic boot\n") +
        "real LZ4 NSO decoder -> loader -> NxModule -> adopted caller -> dispatch\n"
        "entry offset 0: x0=0, x1=real handle; same-thread release; host caller stays alive\n"
        "guest SVC SetHeapSize/GetInfo/QueryMemory; selected heap, bounds and errors checked\n"
        "full 12 GiB sparse heap; 2 MiB active after grow/shrink; guest-initialized TLS=42\n"
        "real wait/signal/release + borrowed-thread completion + diagnostics + HIPC\n"
        "TIPC set:sys; bridge calls=1; guest result=0x600d"
        "\n\nSynthetic host-linked NSO only, not rtld/SDK relocation or game boot.\n"
        "Core IPC/EH are implemented; this fixture does not establish full OS services, "
        "graphics/audio/input or console scheduling.");
}
