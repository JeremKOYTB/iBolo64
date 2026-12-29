// SPDX-License-Identifier: GPL-3.0-or-later

// Writes one line to stderr. It takes no C library lock, so it is safe in a process
// cloned while another thread was logging.
#pragma once

namespace idw {

__attribute__((format(gnu_printf, 1, 2))) void logf(const char* format, ...);

// Every later line of this process begins with it.
void set_log_prefix(const char* prefix);

}  // namespace idw
