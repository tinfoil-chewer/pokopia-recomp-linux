// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include <string>

namespace nxrt::services {
// Opt-in synthetic IFileSystem, named "fs-test" only. Never opens real saves or
// consults configuration. The explicit absolute root must be owner-private, or
// absent with an existing parent (created as 0700, never chmods existing state).
bool register_synthetic_save_service(const std::string& explicit_private_directory,
                                     std::string* error = nullptr);
}
