// SPDX-License-Identifier: GPL-3.0-or-later
#include <nxrecomp/ctx.h>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <csetjmp>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <thread>

extern "C" {
extern const NxModule nxmod_loops, nxmod_supplement;
extern const uint32_t nxmod_loops_lifecycle, nxmod_supplement_lifecycle;
void f_10000(Ctx *), f_10004(Ctx *), f_1000c(Ctx *), f_10014(Ctx *), f_10020(Ctx *);
void f_10328(Ctx *);
void f_90000(Ctx *), resolved_loop(Ctx *);
}
static_assert(sizeof(Ctx) == 880 && offsetof(Ctx, fpcr) == 784);
using namespace std::chrono_literals;
static std::mutex gate;
static std::condition_variable changed;
static bool pause_requested, acknowledged;
static std::atomic<bool> stop_requested;
static std::atomic<unsigned> polls;
static thread_local std::jmp_buf escape;
static bool straight_mode;
static uint64_t previous_x0;

static void require(bool ok, const char *what) {
    if (!ok) {
        std::fprintf(stderr, "FAIL: %s\n", what);
        std::abort();
    }
}
extern "C" void guest_trap(const char *what, uint64_t) {
    std::fprintf(stderr, "guest trap: %s\n", what);
    std::abort();
}
extern "C" void guest_unimpl(uint64_t, uint32_t, const char *what) { guest_trap(what, 0); }
extern "C" void nx_catch_call(Ctx *c, void (*body)(Ctx *, uint64_t)) { body(c, 0); }
extern "C" void call_indirect(Ctx *c, uint64_t addr) {
    for (const NxModule *m : {&nxmod_loops, &nxmod_supplement})
        for (int i = 0; i < m->nfns; ++i)
            if (m->fns[i].addr == addr) { m->fns[i].fn(c); return; }
    guest_trap("unresolved fixture target", addr);
}
extern "C" void nx_guest_checkpoint(Ctx *c) {
    ++polls;
    if (straight_mode) {
        require(c->x[0] - previous_x0 <= 64, "straight-line checkpoint gap exceeds 64 instructions");
        previous_x0 = c->x[0];
        return;
    }
    {
        std::unique_lock lock(gate);
        if (pause_requested) {
            acknowledged = true;
            changed.notify_all();
            changed.wait(lock, [] { return !pause_requested; });
        }
    }
    // No C++ automatic objects survive this test-only escape from an infinite guest loop.
    if (stop_requested) std::longjmp(escape, 1);
}

static void resume_at_pad(Ctx *c) {
    require(nxmod_supplement.nresume == 1, "resume descriptor absent");
    const auto &r = nxmod_supplement.resume[0];
    r.fn(c, r.pad);
}

static void exercise(const char *name, void (*fn)(Ctx *), uint64_t target = 0, bool resumed = false,
                     bool modifies_flags = false) {
    Ctx c{};
    c.x[1] = target;
    c.x[2] = 0x123456789abcdef0ULL;
    c.v[3].d[0] = 0x3ff0000000000000ULL;
    c.v[3].d[1] = 0x7ff8000012345678ULL;
    c.N = c.C = 1;
    c.fpcr = 0x400000;
    c.fpsr = 0x8000000;
    Ctx expected = c;
    polls = 0;
    stop_requested = false;
    pause_requested = acknowledged = false;
    std::thread worker([&] {
        if (!setjmp(escape)) fn(&c);
    });
    const auto deadline = std::chrono::steady_clock::now() + 2s;
    while (polls < 100 && std::chrono::steady_clock::now() < deadline) std::this_thread::yield();
    require(polls >= 100, "pure guest loop never reached checkpoint");
    {
        std::unique_lock lock(gate);
        pause_requested = true;
        require(changed.wait_for(lock, 2s, [] { return acknowledged; }), "pause was not acknowledged");
        const Ctx frozen = c;
        const unsigned frozen_polls = polls;
        std::this_thread::sleep_for(10ms);
        require(!std::memcmp(&frozen, &c, sizeof(c)) && polls == frozen_polls,
                "guest progressed after pause acknowledgement");
        expected.x[0] = c.x[0];
        expected.x[30] = c.x[30];
        expected.fn = c.fn;
        if (modifies_flags) {
            expected.N = c.N; expected.Z = c.Z; expected.C = c.C; expected.V = c.V;
        }
        require(!std::memcmp(&expected, &c, sizeof(c)), "checkpoint changed guest registers, flags or FP state");
        if (resumed) require(c.x[0] == 0, "resume incorrectly executed instructions before landing pad");
        acknowledged = pause_requested = false;
        changed.notify_all();
    }
    const unsigned before = polls;
    const auto resume_deadline = std::chrono::steady_clock::now() + 2s;
    while (polls < before + 100 && std::chrono::steady_clock::now() < resume_deadline) std::this_thread::yield();
    require(polls >= before + 100, "loop did not resume");
    stop_requested = true;
    worker.join();
    std::printf("PASS: %s pauses, freezes and resumes without SVC\n", name);
}

int main() {
    require(nxmod_loops_lifecycle == NXRECOMP_LIFECYCLE_VERSION &&
            nxmod_supplement_lifecycle == NXRECOMP_LIFECYCLE_VERSION, "instrumentation marker absent");
    exercise("branch-only self-loop", f_10000);
    exercise("backward branch loop", f_10004);
    exercise("cross-function tail-call cycle", f_1000c);
    exercise("call/return cycle", f_10014);
    exercise("conditional branch/fall-through loop", f_10328, 0, false, true);
    exercise("indirect fallback interior target", f_90000, 0x90004);
    exercise("resolved jump-table cycle", resolved_loop, 0x90000);
    exercise("landing-pad resume", resume_at_pad, 0x90004, true);
    exercise("indirect fallback cross-function target", f_90000, 0x90008);
    straight_mode = true;
    polls = 0;
    previous_x0 = 0;
    Ctx c{};
    f_10020(&c);
    require(c.x[0] == 193 && polls == 4 && c.x[0] - previous_x0 <= 64,
            "straight-line result or sparse interval polling is incorrect");
    std::puts("PASS: bounded straight-line polling (64 instructions), unchanged guest result");
}
