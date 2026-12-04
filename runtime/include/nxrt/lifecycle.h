// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include <cstddef>
#include <cstdint>

namespace nxrt::lifecycle {
enum class Phase { Running, SuspendRequested, Suspended };
enum class BoundaryKind { Protected, Svc, GuestUnwind };
struct Snapshot {
    Phase phase;
    uint64_t generation;
    size_t participants, parked, waiting, critical;
};
struct BoundaryState { size_t depth, barriers; BoundaryKind outer; };

uint64_t set_suspended(bool suspended); // nonblocking control path; never waits for guest acknowledgement
Snapshot snapshot();
uint64_t suspended_ns();
bool wait_suspended(uint64_t generation, uint32_t timeout_ms); // controller/tests only, never Android UI
void register_guest_thread();
void unregister_guest_thread();
void checkpoint();
bool begin_quiescent_wait(); // only an audited outer SVC wait, with subsystem locks released
void end_quiescent_wait();
BoundaryState boundary_state();
bool restore_boundary_state(BoundaryState saved); // false if a longjmp would abandon protected native frames

// Declare before host/service locals. Drain host work and release its locks before exit checkpointing.
class Boundary {
    bool active_;
    bool barrier_;
public:
    explicit Boundary(BoundaryKind kind = BoundaryKind::Protected);
    ~Boundary();
    Boundary(const Boundary&) = delete;
    Boundary& operator=(const Boundary&) = delete;
};
}

struct Ctx;
extern "C" void nx_guest_checkpoint(Ctx*);
