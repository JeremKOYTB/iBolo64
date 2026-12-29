/* This file is part of the dynarmic project.
 * SPDX-License-Identifier: 0BSD
 */

#pragma once

namespace Dynarmic::IR {

/// What an atomic access does to the value in memory.
enum class AtomicOp {
    Add,
    Clear,
    Eor,
    Set,
    Swap,
};

}  // namespace Dynarmic::IR