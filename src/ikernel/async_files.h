// SPDX-License-Identifier: GPL-3.0-or-later

// POSIX asynchronous input and output.
#pragma once
#include <cstdint>

#include "ikernel/files.h"

namespace idw::ikernel::async_files {

// False when `number` is none of its calls.
bool call(int number, const uint64_t* a, files::Result* result);
// A child has none of its parent's requests.
void reset_after_fork();

}  // namespace idw::ikernel::async_files
