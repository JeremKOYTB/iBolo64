// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once
#include <cstdint>

#include "wrappers/guest_cpu.h"

namespace idroid::isa_compat {

// Code has been mapped a second time, at `to`.
inline void note_copy(uint64_t, uint64_t to, uint64_t size) { idw::GuestCpu::invalidate_all(to, size); }

}  // namespace idroid::isa_compat
