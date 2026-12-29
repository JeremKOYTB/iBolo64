// SPDX-License-Identifier: GPL-3.0-or-later

// POSIX semaphores with a name.
#pragma once
#include <cstdint>

#include "ikernel/files.h"

namespace idw::ikernel::semaphores {

// Called once in every process.
void init();
// False when `number` is none of its calls.
bool call(int number, const uint64_t* a, files::Result* result);

}  // namespace idw::ikernel::semaphores
