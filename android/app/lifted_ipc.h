// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include <string>

bool run_lifted_ipc(std::string& report, bool lifecycle = false, bool automated = false,
                    const std::string& error_context_directory = {});
