// SPDX-License-Identifier: GPL-3.0-or-later

// The psynch system calls.
#pragma once
#include <cstdint>

#include "trap.h"

namespace idroid::psynch {

// False when `number` is none of them.
bool call(int number, const uint64_t* a, trap::Sys* out);
void reset_after_fork();  // in the child

}  // namespace idroid::psynch
