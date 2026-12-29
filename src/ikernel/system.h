// SPDX-License-Identifier: GPL-3.0-or-later

// Questions about the process and the system: ids, limits, code signing, sysctl.
#pragma once
#include <cstdint>

#include "ikernel/files.h"

namespace idw::ikernel::system {

// Runs one of these BSD calls. False when `number` is none of them.
bool call(int number, const uint64_t* a, files::Result* result);

}  // namespace idw::ikernel::system
