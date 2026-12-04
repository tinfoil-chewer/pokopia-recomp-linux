// SPDX-License-Identifier: GPL-3.0-or-later
#include "window_handoff.h"
#include <atomic>
#include <future>
#include <iostream>
#include <stdexcept>

namespace {
void require(bool value, const char* message) {
    if (!value) throw std::runtime_error(message);
}
}
int main() {
    using namespace nxrt::external;
    try {
        WindowMailbox mailbox;
        std::atomic<int> releases{0};
        int fixture = 0;
        const auto owner = mailbox.claim();
        {
            NativeWindow window(reinterpret_cast<ANativeWindow*>(&fixture), [&](ANativeWindow*) { ++releases; });
            require(mailbox.publish(owner, std::move(window), true, true), "initial publication");
        }
        auto first = mailbox.snapshot();
        require(first.active() && !mailbox.status().ready, "publication fabricated backend readiness");
        auto waiter = std::async(std::launch::async, [&] { return mailbox.wait(first.generation, 2000); });
        require(mailbox.publish(owner, {}, false, false), "surface revocation");
        require(!waiter.get().active() && !mailbox.current(first), "worker missed revocation");
        require(releases == 0, "in-flight window reference was released");
        first.window.reset();
        require(releases == 1, "window reference leaked after snapshot release");
        const auto replacement = mailbox.claim();
        require(!mailbox.publish(owner, {}, true, true) && !mailbox.close(owner), "stale Activity changed replacement");
        require(mailbox.snapshot().owner == replacement, "replacement owner lost");
        require(mailbox.publish(replacement, {}, true, true), "replacement publication");
        require(!mailbox.status().active && !mailbox.status().ready, "missing window fabricated readiness");
        require(mailbox.close(replacement) && !mailbox.close(replacement), "owner close not invalidated");
        std::cout << "PASS owned window lifetime, revocation/wakeup, stale Activity rejection and no premature readiness\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << "FAIL " << error.what() << '\n';
        return 1;
    }
}
