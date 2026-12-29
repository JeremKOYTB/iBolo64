// SPDX-License-Identifier: GPL-3.0-or-later

// Who a process is: users, groups, process groups, sessions and personas.
#pragma once
#include <cstdint>

#include "ikernel/files.h"

namespace idw::ikernel::identity {

// Called once, in the first process, after shm::init().
void init();

// Runs a call of this kind. False when `number` is none of them.
bool call(int number, const uint64_t* a, files::Result* result);

}  // namespace idw::ikernel::identity
