// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "nxrt/gfx.h"

namespace nxrt::android_gfx {

// Exercises the production NVN masked-clear and presentation passes with pixel readback.
// Does not install guest NVN entrypoints or imply that guest graphics boot is supported.
bool check_nvn_presentation(gfx::Device& device, gfx::Renderer& renderer, std::string* error);

}  // namespace nxrt::android_gfx
