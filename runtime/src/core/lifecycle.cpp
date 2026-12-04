// SPDX-License-Identifier: GPL-3.0-or-later
#include "nxrt/lifecycle.h"
#include "nxrt/dispatch.h"
#include "nxrt/kernel.h"
#include <atomic>
#include <chrono>
#include <cfenv>
#include <condition_variable>
#include <map>
#include <memory>
#include <mutex>

namespace nxrt::lifecycle {
namespace {
enum class Position { Active, Parked, Waiting };
struct Participant {
    Position position = Position::Active; // gate mutex
    std::atomic<size_t> critical{0};
};
struct Gate {
    std::mutex mutex;
    std::condition_variable changed;
    std::atomic<bool> requested{false};
    uint64_t generation = 0;
    Phase phase = Phase::Running;
    std::chrono::steady_clock::time_point suspended_at{};
    uint64_t suspended_ns = 0;
    std::map<kernel::KThread*, std::unique_ptr<Participant>> participants;
};
Gate& gate() { static Gate value; return value; }
thread_local Participant* participant = nullptr;
thread_local BoundaryState boundary{0, 0, BoundaryKind::Protected};

void update_phase(Gate& g) {
    const Phase before = g.phase;
    g.phase = Phase::Running;
    if (g.requested.load(std::memory_order_relaxed)) {
        g.phase = Phase::Suspended;
        for (const auto& entry : g.participants)
            if (entry.second->position == Position::Active) { g.phase = Phase::SuspendRequested; break; }
    }
    const auto now = std::chrono::steady_clock::now();
    if (before == Phase::Suspended && g.phase != Phase::Suspended)
        g.suspended_ns += std::chrono::duration_cast<std::chrono::nanoseconds>(now - g.suspended_at).count();
    if (before != Phase::Suspended && g.phase == Phase::Suspended) g.suspended_at = now;
    g.changed.notify_all();
}

void park(std::unique_lock<std::mutex>& lock, Gate& g) {
    participant->position = Position::Parked;
    update_phase(g);
    g.changed.wait(lock, [&] { return !g.requested.load(std::memory_order_relaxed); });
    participant->position = Position::Active;
    update_phase(g);
}
}

uint64_t set_suspended(bool value) {
    auto& g = gate();
    std::lock_guard lock(g.mutex);
    if (g.requested.load(std::memory_order_relaxed) != value) {
        ++g.generation;
        g.requested.store(value, std::memory_order_release);
    }
    update_phase(g);
    return g.generation;
}

Snapshot snapshot() {
    auto& g = gate();
    std::lock_guard lock(g.mutex);
    Snapshot out{g.phase, g.generation, g.participants.size(), 0, 0, 0};
    for (const auto& entry : g.participants) {
        out.parked += entry.second->position == Position::Parked;
        out.waiting += entry.second->position == Position::Waiting;
        out.critical += entry.second->critical.load(std::memory_order_relaxed) != 0;
    }

    return out;
}

uint64_t suspended_ns() {
    auto& g = gate();
    std::lock_guard lock(g.mutex);
    return g.suspended_ns + (g.phase == Phase::Suspended ?
        std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now() - g.suspended_at).count() : 0);
}

bool wait_suspended(uint64_t generation, uint32_t timeout_ms) {
    auto& g = gate();
    std::unique_lock lock(g.mutex);
    g.changed.wait_for(lock, std::chrono::milliseconds(timeout_ms),
                       [&] { return g.generation != generation || g.phase == Phase::Suspended; });
    return g.generation == generation && g.phase == Phase::Suspended;
}

void register_guest_thread() {
    auto* thread = kernel::current_thread();
    if (!thread || participant) trap("invalid lifecycle participant registration", 0);
    auto& g = gate();
    {
        std::lock_guard lock(g.mutex);
        auto [it, inserted] = g.participants.emplace(thread, std::make_unique<Participant>());
        if (!inserted) trap("duplicate lifecycle participant", 0);
        participant = it->second.get();
        boundary = {0, 0, BoundaryKind::Protected};
        update_phase(g);
    }
    checkpoint();
}

void unregister_guest_thread() {
    if (!participant) return;
    auto& g = gate();
    std::lock_guard lock(g.mutex);
    g.participants.erase(kernel::current_thread());
    participant = nullptr;
    boundary = {0, 0, BoundaryKind::Protected};
    update_phase(g);
}

void checkpoint() {
    if (!gate().requested.load(std::memory_order_acquire) || !participant || boundary.depth) return;
    std::fenv_t environment;
    if (std::fegetenv(&environment)) trap("cannot preserve guest host-FP environment at lifecycle safepoint", 0);
    {
        auto& g = gate();
        std::unique_lock lock(g.mutex);
        if (g.requested.load(std::memory_order_relaxed)) park(lock, g);
    }
    if (std::fesetenv(&environment)) trap("cannot restore guest host-FP environment after lifecycle safepoint", 0);
}

bool begin_quiescent_wait() {
    if (!participant || boundary.depth != 1 || boundary.outer != BoundaryKind::Svc) return false;
    auto& g = gate();
    std::lock_guard lock(g.mutex);
    participant->position = Position::Waiting;
    update_phase(g);
    return true;
}

void end_quiescent_wait() {
    auto& g = gate();
    std::unique_lock lock(g.mutex);
    // The audited wait dropped all subsystem locks; gate BEFORE reacquiring them.
    if (g.requested.load(std::memory_order_relaxed)) park(lock, g);
    else { participant->position = Position::Active; update_phase(g); }
}

BoundaryState boundary_state() { return boundary; }
bool restore_boundary_state(BoundaryState saved) {
    if (saved.barriers != boundary.barriers) return false;
    boundary = saved;
    if (participant) participant->critical.store(boundary.depth, std::memory_order_relaxed);
    return true;
}

Boundary::Boundary(BoundaryKind kind) : active_(participant != nullptr), barrier_(kind != BoundaryKind::GuestUnwind) {
    if (!active_) return;
    if (!boundary.depth) { checkpoint(); boundary.outer = kind; }
    ++boundary.depth;
    boundary.barriers += barrier_;
    participant->critical.store(boundary.depth, std::memory_order_relaxed);
}
Boundary::~Boundary() {
    if (!active_ || !participant) return; // svcExitThread may already have unregistered
    --boundary.depth;
    boundary.barriers -= barrier_;
    participant->critical.store(boundary.depth, std::memory_order_relaxed);
    if (!boundary.depth) checkpoint();
}
}

extern "C" void nx_guest_checkpoint(Ctx*) { nxrt::lifecycle::checkpoint(); }
