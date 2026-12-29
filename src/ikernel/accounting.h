// SPDX-License-Identifier: GPL-3.0-or-later

// Audit sessions, coalitions, work intervals, eventlinks and other calls that sort work and
// processes for somebody who asks later.
#pragma once
#include <cstdint>

#include "ikernel/files.h"

namespace idw::ikernel::accounting {

// Called once in every process.
void init();
// False when `number` is none of its calls.
bool call(int number, const uint64_t* a, files::Result* result);

// The user that an audit session belongs to, -1: nobody.
int32_t user_of_session(int32_t session);

}  // namespace idw::ikernel::accounting
