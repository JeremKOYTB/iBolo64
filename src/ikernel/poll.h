// SPDX-License-Identifier: GPL-3.0-or-later

// poll() and select().
#pragma once
#include "ikernel/files.h"

namespace idw::ikernel::poll {

// False when `number` is none of them.
bool call(int number, const uint64_t* a, files::Result* result);

}  // namespace idw::ikernel::poll
