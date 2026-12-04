// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include "nxrt/gfx.h"

namespace nxrt::android_gfx {

// One process-wide AM source. Destroy before its Device; old guest handles remain isolated.
class GpuErrorEvents {
public:
    explicit GpuErrorEvents(gfx::Device& device);
    ~GpuErrorEvents();
    GpuErrorEvents(const GpuErrorEvents&) = delete;
    GpuErrorEvents& operator=(const GpuErrorEvents&) = delete;

private:
    struct State;
    std::shared_ptr<State> state_;
    gfx::DeviceLossSubscription subscription_;
};

}  // namespace nxrt::android_gfx
