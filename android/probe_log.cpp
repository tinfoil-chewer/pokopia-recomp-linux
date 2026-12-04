// SPDX-License-Identifier: GPL-3.0-or-later
// Standalone component logger; the Windows runtime logger is not linked into these probes.
#include "nxrt/log.h"
#include <cstdio>

namespace nxrt {
bool log_enabled(LogLevel level) { return level <= LogLevel::Info; }
void logf(LogLevel level, const char* tag, const char* format, ...) {
    if (!log_enabled(level)) return;
    std::fprintf(stderr, "[%s] ", tag);
    va_list args;
    va_start(args, format);
    std::vfprintf(stderr, format, args);
    va_end(args);
    std::fputc('\n', stderr);
}
}  // namespace nxrt
