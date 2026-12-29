/* This file is part of the dynarmic project.
 * SPDX-License-Identifier: 0BSD
 */

#include <utility>
#include <vector>

#include <mcl/stdint.hpp>

#include "dynarmic/ir/basic_block.h"
#include "dynarmic/ir/microinstruction.h"
#include "dynarmic/ir/opcodes.h"
#include "dynarmic/ir/opt/passes.h"

namespace Dynarmic::Optimization {

static bool HasOffset(IR::Opcode op) {
    switch (op) {
    case IR::Opcode::A64ReadMemory8:
    case IR::Opcode::A64ReadMemory16:
    case IR::Opcode::A64ReadMemory32:
    case IR::Opcode::A64ReadMemory64:
    case IR::Opcode::A64ReadMemory128:
    case IR::Opcode::A64WriteMemory8:
    case IR::Opcode::A64WriteMemory16:
    case IR::Opcode::A64WriteMemory32:
    case IR::Opcode::A64WriteMemory64:
    case IR::Opcode::A64WriteMemory128:
        return true;
    default:
        return false;
    }
}

void A64CleanAddresses(IR::Block& block) {
    constexpr s64 max_offset = 1 << 23;  // what the record of an access has room for

    std::vector<std::pair<const IR::Inst*, IR::Value>> cleaned;
    for (auto iter = block.begin(); iter != block.end(); ++iter) {
        if (!HasOffset(iter->GetOpcode()) || iter->GetArg(1).IsImmediate()) {
            continue;
        }

        IR::Value base = iter->GetArg(1);
        s64 offset = 0;
        for (;;) {
            const IR::Inst* const inst = base.GetInst();
            const bool adds = inst->GetOpcode() == IR::Opcode::Add64;
            if ((!adds && inst->GetOpcode() != IR::Opcode::Sub64) || inst->HasAssociatedPseudoOperation()
                || inst->GetArg(0).IsImmediate() || !inst->GetArg(1).IsImmediate()
                || !inst->GetArg(2).IsImmediate() || inst->GetArg(2).GetU1() == adds) {
                break;
            }
            const s64 step = inst->GetArg(1).GetImmediateAsS64();
            if (step <= -max_offset || step >= max_offset) {
                break;
            }
            const s64 next = adds ? offset + step : offset - step;
            if (next <= -max_offset || next >= max_offset) {
                break;
            }
            offset = next;
            base = inst->GetArg(0);
        }

        IR::Value clean;
        for (const auto& [inst, value] : cleaned) {
            if (inst == base.GetInst()) {
                clean = value;
            }
        }
        if (clean.IsEmpty()) {
            clean = IR::Value(&*block.PrependNewInst(iter, IR::Opcode::A64CleanAddress, {base}));
            cleaned.emplace_back(base.GetInst(), clean);
        }
        iter->SetArg(1, clean);
        iter->SetArg(iter->NumArgs() - 1, IR::Value(static_cast<u64>(offset)));
    }
}

}  // namespace Dynarmic::Optimization