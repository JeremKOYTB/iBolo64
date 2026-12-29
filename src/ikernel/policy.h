// SPDX-License-Identifier: GPL-3.0-or-later

// __mac_syscall(): the calls into XNU's security policies.
#pragma once
#include "ikernel/files.h"

namespace idw::ikernel::policy {

// In every process, in the session's order.
void init();

files::Result call(const uint64_t* a);

}  // namespace idw::ikernel::policy
