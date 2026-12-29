// SPDX-License-Identifier: GPL-3.0-or-later

#include "base/log.h"

#include <windows.h>

#include <algorithm>
#include <cstdarg>
#include <cstdio>

namespace idw {
namespace {
char g_prefix[48];
}

void set_log_prefix(const char* prefix) { snprintf(g_prefix, sizeof g_prefix, "%s", prefix); }

void logf(const char* format, ...) {
  char line[1024];
  const int start = snprintf(line, sizeof line, "%s", g_prefix);
  va_list args;
  va_start(args, format);
  const int n = vsnprintf(line + start, sizeof line - 1 - start, format, args);
  va_end(args);
  if (n < 0) return;
  const DWORD size = std::min<DWORD>(static_cast<DWORD>(start + n), sizeof line - 2);
  line[size] = '\n';
  DWORD written;
  WriteFile(GetStdHandle(STD_ERROR_HANDLE), line, size + 1, &written, nullptr);
}

}  // namespace idw
