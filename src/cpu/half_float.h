// SPDX-License-Identifier: GPL-3.0-or-later

// Arithmetic on half-precision numbers and vectors of them (FEAT_FP16), which the JIT does not translate.
#pragma once
#include <cstdint>

#include "cpu/isa_fallback.h"

namespace idw {

// kUnknown: not one of these instructions.
IsaResult execute_half_float(IsaState& cpu, uint32_t insn);

}  // namespace idw
