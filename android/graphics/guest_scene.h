// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include <string>
#include "nvn_app.h"

namespace nxrt::android_gfx {
bool check_guest_nvn(nvnapp::App& app, std::string* error);
bool check_guest_present(nvnapp::App& app, nvnapp::App::CmdBuf& command, std::string* error);
bool check_vertex32(nvnapp::App& app, std::string* error);
}
