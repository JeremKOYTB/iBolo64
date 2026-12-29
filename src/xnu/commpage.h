// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once
#include "ikernel/commpage.h"

namespace idroid::commpage {

using namespace idw::ikernel::commpage;

// Sleeps until absolute_time() reaches `deadline`. Returns a kern_return_t.
uint64_t wait_until(uint64_t deadline);

}  // namespace idroid::commpage
