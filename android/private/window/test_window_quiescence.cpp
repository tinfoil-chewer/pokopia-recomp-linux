// SPDX-License-Identifier: GPL-3.0-or-later
#include "window_handoff.h"
#include "nxrt/kernel.h"
#include "nxrt/lifecycle.h"
#include "nxrt/memory.h"
#include <atomic>
#include <chrono>
#include <iostream>
#include <thread>

int main() {
    namespace life = nxrt::lifecycle;
    namespace kernel = nxrt::kernel;
    using namespace nxrt::external;
    if (!nxrt::mem::init()) return 1;
    WindowMailbox mailbox;
    SurfaceHandoff handoff(mailbox);
    const auto owner = mailbox.claim();
    mailbox.publish(owner, {}, false, false);
    const auto request = mailbox.snapshot();
    std::string error;
    const bool running_refused = handoff.apply(request, nullptr, error) == WindowTransition::Failed && !error.empty();
    std::atomic<bool> entered{false}, drain{false}, failed{false};
    std::thread guest([&] {
        const auto handle = kernel::main_thread_adopt(0x100000, "window-quiescence");
        if (!handle) { failed = true; return; }
        {
            life::Boundary protected_work;
            entered = true;
            while (!drain.load()) std::this_thread::yield();
        }
        kernel::main_thread_release();
    });
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
    while (!entered && !failed && std::chrono::steady_clock::now() < deadline) std::this_thread::yield();
    const auto generation = life::set_suspended(true);
    const bool pending = entered && !life::wait_suspended(generation, 10);
    const bool pending_refused = handoff.apply(request, nullptr, error) == WindowTransition::Failed;
    drain = true;
    const bool quiescent = life::wait_suspended(generation, 5000);
    const bool allowed = handoff.apply(request, nullptr, error) == WindowTransition::Suspended;
    life::set_suspended(false);
    guest.join();
    kernel::kernel_reset();
    nxrt::mem::shutdown();
    if (!running_refused || !pending || !pending_refused || !quiescent || !allowed || failed || mailbox.status().ready) {
        std::cerr << "FAIL native-window transition escaped acknowledged guest quiescence\n";
        return 1;
    }
    std::cout << "PASS real protected guest work prevents window transition until suspension acknowledgement\n";
}
