// SPDX-License-Identifier: GPL-3.0-or-later
// Kernel handle table (include/nxrt/kernel.h). Pattern from SuperMarioWonderRecomp runtime/src/kernel.cpp handle_add/get/close (MIT).
#include "host_sync.h"

#include <functional>
#include <mutex>
#include <new>
#include <unordered_map>

#include "nxrt/gauge.h"
#include "nxrt/kernel.h"
#include "nxrt/log.h"

namespace nxrt::kernel {
namespace {
detail::HostLock g_lock;
std::unordered_map<uint32_t, std::shared_ptr<KObject>> g_handles;
uint32_t g_next = 0x10000;
}  // namespace

uint32_t handle_add(std::shared_ptr<KObject> o) {
    try {
        std::lock_guard lock(g_lock);
        uint32_t h = 0;
        if (g_handles.size() < 0x3000) {          // Horizon's per-process handle table holds 0x400..0x3000 entries
            h = g_next;
            g_next += 1;
            if (g_next >= 0x40000000) g_next = 0x10000;
            g_handles[h] = std::move(o);
        }
        return h;
    } catch (const std::bad_alloc&) {
        NXLOG_E("kernel", "handle_add: handle-table allocation failed");
        return 0;
    }
}

std::shared_ptr<KObject> handle_get(uint32_t h) {
    if (h == kPseudoCurrentThread) {
        KThread* t = current_thread();
        return t ? t->self.lock() : nullptr;
    }
    g_lock.lock_shared();
    auto it = g_handles.find(h);
    std::shared_ptr<KObject> r = it == g_handles.end() ? nullptr : it->second;
    g_lock.unlock_shared();
    return r;
}

void handle_close(uint32_t h) {
    std::shared_ptr<KObject> dying;   // destroyed outside the lock
    g_lock.lock();
    auto it = g_handles.find(h);
    if (it != g_handles.end()) {
        dying = std::move(it->second);
        g_handles.erase(it);
    }
    g_lock.unlock();
}

size_t handle_count() {
    g_lock.lock_shared();
    size_t n = g_handles.size();
    g_lock.unlock_shared();
    return n;
}

void handles_reset() {
    std::unordered_map<uint32_t, std::shared_ptr<KObject>> old;
    g_lock.lock();
    old.swap(g_handles);
    g_next = 0x10000;
    g_lock.unlock();
}

// ---- gauges (include/nxrt/gauge.h): live handles per object type ----
namespace {
// Removes its gauge when the file's statics are torn down (the hooks are declared after g_handles, so they go first).
struct GaugeHook {
    const char* name;
    GaugeHook(const char* n, std::function<int64_t()> f) : name(n) { nxrt::gauge_register(n, std::move(f)); }
    ~GaugeHook() { nxrt::gauge_unregister(name); }
};

// Handle-table entries of one object type: a walk of at most 0x3000 entries under the table lock (shared).
size_t count_type(ObjType t) {
    g_lock.lock_shared();
    size_t n = 0;
    for (const auto& kv : g_handles)
        if (kv.second->type() == t) n++;
    g_lock.unlock_shared();
    return n;
}

GaugeHook gauge_handles("kernel.handles", [] { return static_cast<int64_t>(handle_count()); });
GaugeHook gauge_obj_thread("kernel.obj_thread", [] { return static_cast<int64_t>(count_type(ObjType::Thread)); });
GaugeHook gauge_obj_event("kernel.obj_event", [] { return static_cast<int64_t>(count_type(ObjType::Event)); });
GaugeHook gauge_obj_session("kernel.obj_session", [] { return static_cast<int64_t>(count_type(ObjType::Session)); });
GaugeHook gauge_obj_shared_mem("kernel.obj_shared_mem", [] { return static_cast<int64_t>(count_type(ObjType::SharedMemory)); });
GaugeHook gauge_obj_transfer_mem("kernel.obj_transfer_mem", [] { return static_cast<int64_t>(count_type(ObjType::TransferMemory)); });
GaugeHook gauge_obj_process("kernel.obj_process", [] { return static_cast<int64_t>(count_type(ObjType::Process)); });
GaugeHook gauge_obj_port("kernel.obj_port", [] { return static_cast<int64_t>(count_type(ObjType::Port)); });
}  // namespace

}  // namespace nxrt::kernel
