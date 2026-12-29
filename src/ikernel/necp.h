// SPDX-License-Identifier: GPL-3.0-or-later

// Network paths: Network.framework asks over a NECP descriptor whether and through which interface
// it can reach somebody. The answer is always en0 (ikernel/internet.h).
#pragma once
#include "ikernel/files.h"

namespace idw::ikernel::necp {

struct State;  // of one descriptor

bool readable(State& state);  // some client's result has not been read

// False when `number` is none of them.
bool call(int number, const uint64_t* a, files::Result* result);

}  // namespace idw::ikernel::necp
