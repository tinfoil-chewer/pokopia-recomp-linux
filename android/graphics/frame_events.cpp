// SPDX-License-Identifier: GPL-3.0-or-later
// Graphics-target provider until the full POSIX diagnostics core owns these hooks.
#include "nxrt/diag.h"
#include "nxrt/gauge.h"
#include "nxrt/overlay.h"

#include <atomic>
#include <mutex>
#include <sstream>
#include <vector>

namespace nxrt {
namespace {
std::atomic<uint64_t> frames{0};
std::atomic<uint64_t> progress{0};
std::atomic<int> backlog{0};
std::atomic<void (*)()> listener{nullptr};
std::mutex reports_mutex;
std::vector<std::string (*)()> reports;
}

void diag_set_frame_listener(void (*function)()) { listener.store(function, std::memory_order_release); }
void diag_frame_tick_nolisten() { frames.fetch_add(1, std::memory_order_relaxed); }
void diag_frame_tick() {
    frames.fetch_add(1, std::memory_order_relaxed);
    soak_note_frame();
    if (auto function = listener.load(std::memory_order_acquire)) function();
}
uint64_t diag_frame_count() { return frames.load(std::memory_order_relaxed); }
void diag_progress() { progress.fetch_add(1, std::memory_order_relaxed); }

void diag_add_report(std::string (*function)()) {
    std::lock_guard lock(reports_mutex);
    reports.push_back(function);
}

std::string diag_thread_dump() {
    std::ostringstream text;
    text << "POSIX graphics diagnostics: registered-thread metadata and reports only; native stack capture unavailable\n";
    text << "frames=" << diag_frame_count() << " progress=" << progress.load(std::memory_order_relaxed)
         << " shader_backlog=" << gfx::shader_backlog() << '\n';
    for (const auto& thread : diag_threads())
        text << thread.name << " host_tid=" << thread.host_tid << " guest_tid=" << thread.guest_tid << '\n';
    std::vector<std::string (*)()> snapshot;
    {
        std::lock_guard lock(reports_mutex);
        snapshot = reports;
    }
    for (auto function : snapshot)
        if (function) text << function();
    return text.str();
}
namespace gfx {
void set_shader_backlog(int pending) { backlog.store(pending < 0 ? 0 : pending, std::memory_order_relaxed); }
int shader_backlog() { return backlog.load(std::memory_order_relaxed); }
}
}  // namespace nxrt
