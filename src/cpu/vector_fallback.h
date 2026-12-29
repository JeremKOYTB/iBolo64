// SPDX-License-Identifier: GPL-3.0-or-later

// The vector instructions the JIT does not translate, other than arithmetic on half-precision numbers:
// saturating and rounding arithmetic, matrix and dot products, widening of half-precision products and
// rounding to numbers that fit an integer. Also SETF8, SETF16 and SB.
#pragma once
#include <cstdint>

#include "cpu/isa_fallback.h"

namespace idw {

// kUnknown: not one of these instructions.
IsaResult execute_vector_fallback(IsaState& cpu, uint32_t insn);

}  // namespace idw
