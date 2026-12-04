// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include <cstdint>
#include <functional>
#include <string>

namespace nxrt::android_gfx {
struct HostViOptions {
    // Must include current retained-surface/controller generation readiness.
    // The adapter separately requires the real production backend_can_present().
    std::function<bool()> controller_ready;
    // Optional explicit idle/no-guest policy, including the accepted display count.
    // Allows borrowing the existing VI/NVN window for selector zero, not creating
    // guest windows, streaming or console-driver initialization.
    std::function<bool(int32_t)> idle_individual_displays_allowed;
};
// Explicit opt-in before module linking; no gsv/nvdrv services are registered.
bool install_host_vi_adapter(HostViOptions options, std::string& error);
// Quiesce all guest callers first, before destroying their Device or mappings.
// Persistent HLE thunks subsequently refuse rather than retaining caller state.
void revoke_host_vi_adapter();
}
