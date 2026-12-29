/* This file is part of the dynarmic project.
 * SPDX-License-Identifier: 0BSD
 */

#include "dynarmic/frontend/A64/translate/impl/impl.h"

namespace Dynarmic::A64 {

static IR::U64 Base(TranslatorVisitor& v, Reg Rn) {
    return Rn == Reg::SP ? IR::U64{v.SP(64)} : IR::U64{v.X(64, Rn)};
}

// A locked instruction of the host has every ordering that A and R can ask for.
static bool Modify(TranslatorVisitor& v, Imm<2> size, Reg Rs, Reg Rn, Reg Rt, IR::AtomicOp op) {
    const size_t datasize = 8 << size.ZeroExtend<size_t>();
    const size_t regsize = datasize == 64 ? 64 : 32;
    const IR::U64 address = Base(v, Rn);
    const IR::UAny operand = v.X(datasize, Rs);
    const IR::UAny old = v.ir.AtomicModify(address, operand, op);
    if (Rt != Reg::ZR) {
        v.X(regsize, Rt, v.ZeroExtend(old, regsize));
    }
    return true;
}

bool TranslatorVisitor::LDADD(Imm<2> size, bool, bool, Reg Rs, Reg Rn, Reg Rt) {
    return Modify(*this, size, Rs, Rn, Rt, IR::AtomicOp::Add);
}

bool TranslatorVisitor::LDCLR(Imm<2> size, bool, bool, Reg Rs, Reg Rn, Reg Rt) {
    return Modify(*this, size, Rs, Rn, Rt, IR::AtomicOp::Clear);
}

bool TranslatorVisitor::LDEOR(Imm<2> size, bool, bool, Reg Rs, Reg Rn, Reg Rt) {
    return Modify(*this, size, Rs, Rn, Rt, IR::AtomicOp::Eor);
}

bool TranslatorVisitor::LDSET(Imm<2> size, bool, bool, Reg Rs, Reg Rn, Reg Rt) {
    return Modify(*this, size, Rs, Rn, Rt, IR::AtomicOp::Set);
}

bool TranslatorVisitor::SWP(Imm<2> size, bool, bool, Reg Rs, Reg Rn, Reg Rt) {
    return Modify(*this, size, Rs, Rn, Rt, IR::AtomicOp::Swap);
}

bool TranslatorVisitor::CAS(Imm<2> size, bool, Reg Rs, bool, Reg Rn, Reg Rt) {
    const size_t datasize = 8 << size.ZeroExtend<size_t>();
    const size_t regsize = datasize == 64 ? 64 : 32;
    const IR::U64 address = Base(*this, Rn);
    const IR::UAny expected = X(datasize, Rs);
    const IR::UAny desired = X(datasize, Rt);
    const IR::UAny old = ir.CompareExchange(address, expected, desired);
    if (Rs != Reg::ZR) {
        X(regsize, Rs, ZeroExtend(old, regsize));
    }
    return true;
}

bool TranslatorVisitor::CASP(bool sz, bool, Reg Rs, bool, Reg Rn, Reg Rt) {
    if ((RegNumber(Rs) | RegNumber(Rt)) & 1) {
        return UnallocatedEncoding();
    }
    const Reg Rs2 = static_cast<Reg>(RegNumber(Rs) | 1), Rt2 = static_cast<Reg>(RegNumber(Rt) | 1);
    const IR::U64 address = Base(*this, Rn);
    if (sz) {
        const IR::U128 expected = ir.Pack2x64To1x128(X(64, Rs), X(64, Rs2));
        const IR::U128 desired = ir.Pack2x64To1x128(X(64, Rt), X(64, Rt2));
        const IR::U128 old = ir.CompareExchange128(address, expected, desired);
        X(64, Rs, ir.VectorGetElement(64, old, 0));
        X(64, Rs2, ir.VectorGetElement(64, old, 1));
    } else {
        const IR::U64 expected = ir.Pack2x32To1x64(X(32, Rs), X(32, Rs2));
        const IR::U64 desired = ir.Pack2x32To1x64(X(32, Rt), X(32, Rt2));
        const IR::U64 old{ir.CompareExchange(address, expected, desired)};
        X(32, Rs, ir.LeastSignificantWord(old));
        X(32, Rs2, ir.MostSignificantWord(old).result);
    }
    return true;
}

// Loads of the host are never seen before an earlier load, which is all these need.
bool TranslatorVisitor::LDAPR(Imm<2> size, Reg Rn, Reg Rt) {
    const size_t datasize = 8 << size.ZeroExtend<size_t>();
    const size_t regsize = datasize == 64 ? 64 : 32;
    const IR::UAnyU128 data = Mem(Base(*this, Rn), datasize / 8, IR::AccType::NORMAL);
    X(regsize, Rt, ZeroExtend(data, regsize));
    return true;
}

bool TranslatorVisitor::LDAPUR(Imm<2> size, Imm<2> opc, Imm<9> imm9, Reg Rn, Reg Rt) {
    const size_t datasize = 8 << size.ZeroExtend<size_t>();
    const size_t kind = opc.ZeroExtend<size_t>();
    if (kind >= 2 && (datasize == 64 || (datasize == 32 && kind == 3))) {
        return UnallocatedEncoding();
    }
    const IR::U64 address = ir.Add(Base(*this, Rn), ir.Imm64(imm9.SignExtend<u64>()));
    if (kind == 0) {
        Mem(address, datasize / 8, IR::AccType::ORDERED, X(datasize, Rt));
        return true;
    }
    const IR::UAnyU128 data = Mem(address, datasize / 8, IR::AccType::NORMAL);
    if (kind == 1) {
        const size_t regsize = datasize == 64 ? 64 : 32;
        X(regsize, Rt, ZeroExtend(data, regsize));
    } else {
        const size_t regsize = kind == 2 ? 64 : 32;
        X(regsize, Rt, SignExtend(data, regsize));
    }
    return true;
}

}  // namespace Dynarmic::A64