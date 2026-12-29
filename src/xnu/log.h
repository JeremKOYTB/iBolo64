// SPDX-License-Identifier: GPL-3.0-or-later

// Logging as iDroid's modules use it.
#pragma once
#include <cstdint>

#include "base/log.h"

namespace idroid {

enum class Log : uint32_t { kTrap = 1, kMissing = 2, kLoad = 4, kFrames = 8 };

inline uint32_t g_log_mask = 0;
inline bool log_on(Log l) { return (g_log_mask & static_cast<uint32_t>(l)) != 0; }

using idw::logf;
[[noreturn]] void fatal(const char* what);

}  // namespace idroid

#define ILOG(kind, ...)                                                     \
  do {                                                                      \
    if (::idroid::log_on(::idroid::Log::kind)) ::idroid::logf(__VA_ARGS__); \
  } while (0)
