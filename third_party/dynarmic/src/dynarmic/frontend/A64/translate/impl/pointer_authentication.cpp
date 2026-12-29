/* This file is part of the dynarmic project.
 * SPDX-License-Identifier: 0BSD
 */

// The keys are off: signing and authenticating leave a pointer as it is.

#include "dynarmic/frontend/A64/translate/impl/impl.h"

namespace Dynarmic::A64 {

bool TranslatorVisitor::PACIA_1(bool, Reg, Reg) { return true; }
bool TranslatorVisitor::PACIB_1(bool, Reg, Reg) { return true; }
bool TranslatorVisitor::PACDA(bool, Reg, Reg) { return true; }
bool TranslatorVisitor::PACDB(bool, Reg, Reg) { return true; }
bool TranslatorVisitor::AUTIA_1(bool, Reg, Reg) { return true; }
bool TranslatorVisitor::AUTIB_1(bool, Reg, Reg) { return true; }
bool TranslatorVisitor::AUTDA(bool, Reg, Reg) { return true; }
bool TranslatorVisitor::AUTDB(bool, Reg, Reg) { return true; }

// Bits 54 to 47 become those of bit 55 again.
bool TranslatorVisitor::XPAC_1(bool, Reg Rd) {
    constexpr u64 pac_bits = 0x007F800000000000;
    const IR::U64 value = X(64, Rd);
    const IR::U64 sign = ir.ArithmeticShiftRight(ir.LogicalShiftLeft(value, ir.Imm8(8)), ir.Imm8(63));
    X(64, Rd, ir.Or(ir.And(value, ir.Imm64(~pac_bits)), ir.And(sign, ir.Imm64(pac_bits))));
    return true;
}

// Results are only compared with those of this function: any that depends on both will do.
bool TranslatorVisitor::PACGA(Reg Rm, Reg Rn, Reg Rd) {
    const IR::U64 modifier = Rm == Reg::SP ? IR::U64{SP(64)} : IR::U64{X(64, Rm)};
    const IR::U64 mixed = ir.Eor(ir.Mul(X(64, Rn), ir.Imm64(0x9E3779B97F4A7C15)), modifier);
    X(64, Rd, ir.And(ir.Mul(mixed, ir.Imm64(0xBF58476D1CE4E5B9)), ir.Imm64(0xFFFFFFFF00000000)));
    return true;
}

bool TranslatorVisitor::BRA(bool, bool, Reg Rn, Reg) {
    return BR(Rn);
}

bool TranslatorVisitor::BLRA(bool, bool, Reg Rn, Reg) {
    return BLR(Rn);
}

bool TranslatorVisitor::RETA(bool) {
    return RET(Reg::R30);
}

bool TranslatorVisitor::LDRA(bool, bool S, Imm<9> imm9, bool W, Reg Rn, Reg Rt) {
    const s64 offset = concatenate(Imm<1>{S}, imm9).SignExtend<s64>() * 8;
    const IR::U64 base = Rn == Reg::SP ? IR::U64{SP(64)} : IR::U64{X(64, Rn)};
    const IR::U64 address = ir.Add(base, ir.Imm64(static_cast<u64>(offset)));
    const IR::U64 data = Mem(address, 8, IR::AccType::NORMAL);
    if (W) {
        if (Rn == Reg::SP) {
            SP(64, address);
        } else {
            X(64, Rn, address);
        }
    }
    X(64, Rt, data);
    return true;
}

}  // namespace Dynarmic::A64