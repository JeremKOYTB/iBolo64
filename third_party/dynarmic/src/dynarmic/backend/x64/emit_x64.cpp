/* This file is part of the dynarmic project.
 * Copyright (c) 2016 MerryMage
 * SPDX-License-Identifier: 0BSD
 */

#include "dynarmic/backend/x64/emit_x64.h"

#include <atomic>

#include <iterator>

#include <mcl/assert.hpp>
#include <mcl/bit/bit_field.hpp>
#include <mcl/scope_exit.hpp>
#include <mcl/stdint.hpp>
#include <tsl/robin_set.h>

#include "dynarmic/backend/x64/block_of_code.h"
#include "dynarmic/backend/x64/nzcv_util.h"
#include "dynarmic/backend/x64/perf_map.h"
#include "dynarmic/backend/x64/stack_layout.h"
#include "dynarmic/backend/x64/verbose_debugging_output.h"
#include "dynarmic/common/variant_util.h"
#include "dynarmic/frontend/A64/a64_location_descriptor.h"
#include "dynarmic/ir/basic_block.h"
#include "dynarmic/ir/microinstruction.h"
#include "dynarmic/ir/opcodes.h"

// TODO: Have ARM flags in host flags and not have them use up GPR registers unless necessary.
// TODO: Actually implement that proper instruction selector you've always wanted to sweetheart.

namespace Dynarmic::Backend::X64 {

using namespace Xbyak::util;

EmitContext::EmitContext(RegAlloc& reg_alloc, IR::Block& block)
        : reg_alloc(reg_alloc), block(block) {}

EmitContext::~EmitContext() = default;

void EmitContext::EraseInstruction(IR::Inst* inst) {
    block.Instructions().erase(inst);
    inst->ClearArgs();
}

void EmitX64::StoreDisplacement(s32* displacement, CodePtr target) {
    const s64 distance = reinterpret_cast<s64>(target) - reinterpret_cast<s64>(displacement + 1);
    std::atomic_ref<s32>{*displacement}.store(static_cast<s32>(distance), std::memory_order_release);
}

EmitX64::EmitX64(BlockOfCode& code)
        : code(code) {
    exception_handler.Register(code);
    block_descriptors.max_load_factor(0.8f);
    first_links.max_load_factor(0.8f);
}

EmitX64::~EmitX64() = default;

std::optional<EmitX64::BlockDescriptor> EmitX64::GetBasicBlock(IR::LocationDescriptor descriptor) const {
    if (code.shared) {
        const u32 offset = code.shared->Find(descriptor.Value());
        return offset ? std::make_optional(BlockDescriptor{code.getCode<const u8*>() + offset, 0}) : std::nullopt;
    }
    const auto iter = block_descriptors.find(descriptor);
    if (iter == block_descriptors.end()) {
        return std::nullopt;
    }
    return BlockDescriptor{code.getCode<const u8*>() + iter->second.offset, iter->second.size};
}

void EmitX64::EmitVoid(EmitContext&, IR::Inst*) {
}

void EmitX64::EmitIdentity(EmitContext& ctx, IR::Inst* inst) {
    auto args = ctx.reg_alloc.GetArgumentInfo(inst);
    if (!args[0].IsImmediate()) {
        ctx.reg_alloc.DefineValue(inst, args[0]);
    }
}

void EmitX64::EmitBreakpoint(EmitContext&, IR::Inst*) {
    code.int3();
}

void EmitX64::EmitCallHostFunction(EmitContext& ctx, IR::Inst* inst) {
    auto args = ctx.reg_alloc.GetArgumentInfo(inst);
    ctx.reg_alloc.HostCall(nullptr, args[1], args[2], args[3]);
    code.mov(rax, args[0].GetImmediateU64());
    code.call(rax);
}

void EmitX64::PushRSBHelper(Xbyak::Reg64 loc_desc_reg, Xbyak::Reg64 index_reg, IR::LocationDescriptor target) {
    using namespace Xbyak::util;

    code.mov(index_reg.cvt32(), dword[r15 + code.GetJitStateInfo().offsetof_rsb_ptr]);

    code.mov(loc_desc_reg, target.Value());

    s32* const displacement = EmitPatchable({0x48, 0x8D, 0x0D});  // lea rcx, [rip + displacement]
    AddLink(target, displacement);
    const auto block = GetBasicBlock(target);
    StoreDisplacement(displacement, block ? block->entrypoint : code.GetReturnFromRunCodeAddress());

    code.mov(qword[r15 + index_reg * 8 + code.GetJitStateInfo().offsetof_rsb_location_descriptors], loc_desc_reg);
    code.mov(qword[r15 + index_reg * 8 + code.GetJitStateInfo().offsetof_rsb_codeptrs], rcx);

    code.add(index_reg.cvt32(), 1);
    code.and_(index_reg.cvt32(), u32(code.GetJitStateInfo().rsb_ptr_mask));
    code.mov(dword[r15 + code.GetJitStateInfo().offsetof_rsb_ptr], index_reg.cvt32());
}

void EmitX64::EmitVerboseDebuggingOutput(RegAlloc& reg_alloc) {
    code.sub(rsp, sizeof(RegisterData));
    code.stmxcsr(dword[rsp + offsetof(RegisterData, mxcsr)]);
    for (int i = 0; i < 16; i++) {
        if (rsp.getIdx() == i) {
            continue;
        }
        code.mov(qword[rsp + offsetof(RegisterData, gprs) + sizeof(u64) * i], Xbyak::Reg64{i});
    }
    for (int i = 0; i < 16; i++) {
        code.movaps(xword[rsp + offsetof(RegisterData, xmms) + 2 * sizeof(u64) * i], Xbyak::Xmm{i});
    }
    code.lea(rax, ptr[rsp + sizeof(RegisterData) + offsetof(StackLayout, spill)]);
    code.mov(xword[rsp + offsetof(RegisterData, spill)], rax);

    reg_alloc.EmitVerboseDebuggingOutput();

    for (int i = 0; i < 16; i++) {
        if (rsp.getIdx() == i) {
            continue;
        }
        code.mov(Xbyak::Reg64{i}, qword[rsp + offsetof(RegisterData, gprs) + sizeof(u64) * i]);
    }
    for (int i = 0; i < 16; i++) {
        code.movaps(Xbyak::Xmm{i}, xword[rsp + offsetof(RegisterData, xmms) + 2 * sizeof(u64) * i]);
    }
    code.ldmxcsr(dword[rsp + offsetof(RegisterData, mxcsr)]);
    code.add(rsp, sizeof(RegisterData));
}

void EmitX64::EmitPushRSB(EmitContext& ctx, IR::Inst* inst) {
    auto args = ctx.reg_alloc.GetArgumentInfo(inst);
    ASSERT(args[0].IsImmediate());
    const u64 unique_hash_of_target = args[0].GetImmediateU64();

    ctx.reg_alloc.ScratchGpr(HostLoc::RCX);
    const Xbyak::Reg64 loc_desc_reg = ctx.reg_alloc.ScratchGpr();
    const Xbyak::Reg64 index_reg = ctx.reg_alloc.ScratchGpr();

    PushRSBHelper(loc_desc_reg, index_reg, IR::LocationDescriptor{unique_hash_of_target});
}

void EmitX64::EmitGetCarryFromOp(EmitContext& ctx, IR::Inst* inst) {
    ctx.reg_alloc.RegisterPseudoOperation(inst);
}

void EmitX64::EmitGetOverflowFromOp(EmitContext& ctx, IR::Inst* inst) {
    ctx.reg_alloc.RegisterPseudoOperation(inst);
}

void EmitX64::EmitGetGEFromOp(EmitContext& ctx, IR::Inst* inst) {
    ctx.reg_alloc.RegisterPseudoOperation(inst);
}

void EmitX64::EmitGetUpperFromOp(EmitContext& ctx, IR::Inst* inst) {
    ctx.reg_alloc.RegisterPseudoOperation(inst);
}

void EmitX64::EmitGetLowerFromOp(EmitContext& ctx, IR::Inst* inst) {
    ctx.reg_alloc.RegisterPseudoOperation(inst);
}

void EmitX64::EmitGetNZFromOp(EmitContext& ctx, IR::Inst* inst) {
    if (ctx.reg_alloc.IsValueLive(inst)) {
        ctx.reg_alloc.RegisterPseudoOperation(inst);
        return;
    }

    auto args = ctx.reg_alloc.GetArgumentInfo(inst);

    const int bitsize = [&] {
        switch (args[0].GetType()) {
        case IR::Type::U8:
            return 8;
        case IR::Type::U16:
            return 16;
        case IR::Type::U32:
            return 32;
        case IR::Type::U64:
            return 64;
        default:
            UNREACHABLE();
        }
    }();

    const Xbyak::Reg64 nz = ctx.reg_alloc.ScratchGpr(HostLoc::RAX);
    const Xbyak::Reg value = ctx.reg_alloc.UseGpr(args[0]).changeBit(bitsize);
    code.test(value, value);
    code.lahf();
    code.movzx(eax, ah);
    ctx.reg_alloc.DefineValue(inst, nz);
}

void EmitX64::EmitGetNZCVFromOp(EmitContext& ctx, IR::Inst* inst) {
    if (ctx.reg_alloc.IsValueLive(inst)) {
        ctx.keeps_host_flags = true;
        ctx.reg_alloc.RegisterPseudoOperation(inst);
        return;
    }

    auto args = ctx.reg_alloc.GetArgumentInfo(inst);

    const int bitsize = [&] {
        switch (args[0].GetType()) {
        case IR::Type::U8:
            return 8;
        case IR::Type::U16:
            return 16;
        case IR::Type::U32:
            return 32;
        case IR::Type::U64:
            return 64;
        default:
            UNREACHABLE();
        }
    }();

    const Xbyak::Reg64 nzcv = ctx.reg_alloc.ScratchGpr(HostLoc::RAX);
    const Xbyak::Reg value = ctx.reg_alloc.UseGpr(args[0]).changeBit(bitsize);
    code.test(value, value);
    code.lahf();
    code.mov(al, 0);
    ctx.reg_alloc.DefineValue(inst, nzcv);
    ctx.SetHostFlags(inst);
}

void EmitX64::EmitGetCFlagFromNZCV(EmitContext& ctx, IR::Inst* inst) {
    auto args = ctx.reg_alloc.GetArgumentInfo(inst);

    if (args[0].IsImmediate()) {
        const Xbyak::Reg32 result = ctx.reg_alloc.ScratchGpr().cvt32();
        const u32 value = (args[0].GetImmediateU32() >> 8) & 1;
        code.mov(result, value);
        ctx.reg_alloc.DefineValue(inst, result);
    } else {
        const Xbyak::Reg32 result = ctx.reg_alloc.UseScratchGpr(args[0]).cvt32();
        code.shr(result, 8);
        code.and_(result, 1);
        ctx.reg_alloc.DefineValue(inst, result);
    }
}

void EmitX64::EmitNZCVFromPackedFlags(EmitContext& ctx, IR::Inst* inst) {
    auto args = ctx.reg_alloc.GetArgumentInfo(inst);

    if (args[0].IsImmediate()) {
        const Xbyak::Reg32 nzcv = ctx.reg_alloc.ScratchGpr().cvt32();
        u32 value = 0;
        value |= mcl::bit::get_bit<31>(args[0].GetImmediateU32()) ? (1 << 15) : 0;
        value |= mcl::bit::get_bit<30>(args[0].GetImmediateU32()) ? (1 << 14) : 0;
        value |= mcl::bit::get_bit<29>(args[0].GetImmediateU32()) ? (1 << 8) : 0;
        value |= mcl::bit::get_bit<28>(args[0].GetImmediateU32()) ? (1 << 0) : 0;
        code.mov(nzcv, value);
        ctx.reg_alloc.DefineValue(inst, nzcv);
    } else if (code.HasHostFeature(HostFeature::FastBMI2)) {
        const Xbyak::Reg32 nzcv = ctx.reg_alloc.UseScratchGpr(args[0]).cvt32();
        const Xbyak::Reg32 tmp = ctx.reg_alloc.ScratchGpr().cvt32();

        code.shr(nzcv, 28);
        code.mov(tmp, NZCV::x64_mask);
        code.pdep(nzcv, nzcv, tmp);

        ctx.reg_alloc.DefineValue(inst, nzcv);
    } else {
        const Xbyak::Reg32 nzcv = ctx.reg_alloc.UseScratchGpr(args[0]).cvt32();

        code.shr(nzcv, 28);
        code.imul(nzcv, nzcv, NZCV::to_x64_multiplier);
        code.and_(nzcv, NZCV::x64_mask);

        ctx.reg_alloc.DefineValue(inst, nzcv);
    }
}

void EmitX64::EmitAddCycles(size_t cycles) {
    ASSERT(cycles < std::numeric_limits<s32>::max());
    code.sub(qword[rsp + ABI_SHADOW_SPACE + offsetof(StackLayout, cycles_remaining)], static_cast<u32>(cycles));
}

bool EmitX64::IsZeroExtended(const IR::Value& value) {
    if (value.IsImmediate()) {
        return false;
    }
    const IR::Inst* const inst = value.GetInst();
    switch (inst->GetOpcode()) {
    case IR::Opcode::A64GetW:
    case IR::Opcode::A64ReadMemory32:
    case IR::Opcode::LeastSignificantWord:
    case IR::Opcode::ZeroExtendByteToWord:
    case IR::Opcode::ZeroExtendHalfToWord:
    case IR::Opcode::Add32:
    case IR::Opcode::Sub32:
    case IR::Opcode::Mul32:
    case IR::Opcode::And32:
    case IR::Opcode::AndNot32:
    case IR::Opcode::ConditionalSelect32:
        return true;
    case IR::Opcode::LogicalShiftLeft32:
    case IR::Opcode::LogicalShiftRight32:
    case IR::Opcode::ArithmeticShiftRight32:
        return inst->GetArg(1).IsImmediate() && !inst->GetArg(1).IsZero();
    default:
        return false;
    }
}

u8 EmitX64::ConditionCode(IR::Cond cond) {
    switch (cond) {
    case IR::Cond::EQ:
        return 0x4;
    case IR::Cond::NE:
        return 0x5;
    case IR::Cond::CS:
        return 0x2;
    case IR::Cond::CC:
        return 0x3;
    case IR::Cond::MI:
        return 0x8;
    case IR::Cond::PL:
        return 0x9;
    case IR::Cond::VS:
        return 0x0;
    case IR::Cond::VC:
        return 0x1;
    case IR::Cond::HI:
        return 0x7;
    case IR::Cond::LS:
        return 0x6;
    case IR::Cond::GE:
        return 0xD;
    case IR::Cond::LT:
        return 0xC;
    case IR::Cond::GT:
        return 0xF;
    case IR::Cond::LE:
        return 0xE;
    default:
        ASSERT_FALSE("the condition is always true");
    }
}

Xbyak::Label EmitX64::EmitCond(IR::Cond cond, std::optional<Xbyak::Reg32> nzcv) {
    Xbyak::Label pass;

    if (!nzcv) {
        code.mov(eax, dword[r15 + code.GetJitStateInfo().offsetof_cpsr_nzcv]);
    } else if (nzcv->getIdx() != eax.getIdx()) {
        code.mov(eax, *nzcv);
    }

    code.LoadRequiredFlagsForCondFromRax(cond);

    switch (cond) {
    case IR::Cond::EQ:
        code.jz(pass);
        break;
    case IR::Cond::NE:
        code.jnz(pass);
        break;
    case IR::Cond::CS:
        code.jc(pass);
        break;
    case IR::Cond::CC:
        code.jnc(pass);
        break;
    case IR::Cond::MI:
        code.js(pass);
        break;
    case IR::Cond::PL:
        code.jns(pass);
        break;
    case IR::Cond::VS:
        code.jo(pass);
        break;
    case IR::Cond::VC:
        code.jno(pass);
        break;
    case IR::Cond::HI:
        code.ja(pass);
        break;
    case IR::Cond::LS:
        code.jna(pass);
        break;
    case IR::Cond::GE:
        code.jge(pass);
        break;
    case IR::Cond::LT:
        code.jl(pass);
        break;
    case IR::Cond::GT:
        code.jg(pass);
        break;
    case IR::Cond::LE:
        code.jle(pass);
        break;
    default:
        ASSERT_MSG(false, "Unknown cond {}", static_cast<size_t>(cond));
        break;
    }

    return pass;
}

EmitX64::BlockDescriptor EmitX64::RegisterBlock(const IR::LocationDescriptor& descriptor, CodePtr entrypoint, size_t size) {
    PerfMapRegister(entrypoint, code.getCurr(), LocationDescriptorToFriendlyName(descriptor));
    if (code.shared) {
        const auto offset = [this](CodePtr ptr) { return static_cast<u32>(static_cast<const u8*>(ptr) - code.getCode<const u8*>()); };
        u32 at = code.shared->Finish(descriptor.Value(), offset(entrypoint), offset(code.getCurr()), offset(cold), shared_accesses);
        shared_accesses.clear();
        while (at != 0) {
            SetLink(code.shared->NextLink(SharedCode::ShardOf(descriptor.Value()), at), entrypoint);
        }
        return BlockDescriptor{entrypoint, size};
    }
    Patch(descriptor, entrypoint);

    const Place place{static_cast<u32>(static_cast<const u8*>(entrypoint) - code.getCode<const u8*>()), static_cast<u32>(size)};
    block_descriptors.insert({IR::LocationDescriptor{descriptor.Value()}, place});
    return BlockDescriptor{entrypoint, size};
}

void EmitX64::EmitTerminal(IR::Terminal terminal, IR::LocationDescriptor initial_location, bool is_single_step) {
    Common::VisitVariant<void>(terminal, [this, initial_location, is_single_step](auto x) {
        using T = std::decay_t<decltype(x)>;
        if constexpr (!std::is_same_v<T, IR::Term::Invalid>) {
            this->EmitTerminalImpl(x, initial_location, is_single_step);
        } else {
            ASSERT_MSG(false, "Invalid terminal");
        }
    });
}

void EmitX64::AddLink(const IR::LocationDescriptor& target_desc, s32* displacement) {
    const auto offset = static_cast<u32>(reinterpret_cast<u8*>(displacement) - code.getCode<u8*>());
    if (code.shared) {
        if (SharedCode::Covers(target_desc.Value() & A64::LocationDescriptor::pc_mask)) {
            shared_links.push_back({target_desc.Value(), offset});
        }
        return;
    }
    u32& first = first_links[target_desc];
    links.push_back({offset, first});
    first = static_cast<u32>(links.size());
}

void EmitX64::Patch(const IR::LocationDescriptor& target_desc, CodePtr target_code_ptr) {
    const auto iter = first_links.find(target_desc);
    if (iter == first_links.end()) {
        return;
    }
    for (u32 at = iter->second; at != 0; at = links[at - 1].next) {
        SetLink(links[at - 1].displacement, target_code_ptr);
    }
}

void EmitX64::SetLink(u32 offset, CodePtr target_code_ptr) {
    u8* const place = const_cast<u8*>(code.getCode<const u8*>()) + offset;
    s32* const displacement = reinterpret_cast<s32*>(place);
    switch (place[-1]) {
    case 0xE8:  // call
        StoreDisplacement(displacement, target_code_ptr ? static_cast<const u8*>(target_code_ptr) - 1 : leave_uncalled);
        break;
    case 0x0D:  // lea rcx
        StoreDisplacement(displacement, target_code_ptr ? target_code_ptr : code.GetReturnFromRunCodeAddress());
        break;
    default:
        StoreDisplacement(displacement, target_code_ptr ? target_code_ptr : displacement + 1);
        break;
    }
}

void EmitX64::SetCold(u32 offset) {
    cold = const_cast<u8*>(code.getCode<const u8*>()) + offset;
}

void EmitX64::LinkShared(const std::vector<SharedCode::Link>& links) {
    SharedCode& shared = *code.shared;
    for (const SharedCode::Link& link : links) {
        if (!shared.Find(link.target)) {
            const size_t shard = SharedCode::ShardOf(link.target);
            shared.Lock(shard);
            shared.AddLink(link);
            shared.Unlock(shard);
        }
        // Whoever emits the target from now on sees the link.
        if (const u32 offset = shared.Find(link.target)) {
            SetLink(link.displacement, code.getCode<const u8*>() + offset);
        }
    }
}

s32* EmitX64::EmitPatchable(std::initializer_list<u8> opcode) {
    while ((code.getCurr<uintptr_t>() + opcode.size()) % 8 > 8 - sizeof(s32)) {
        code.nop();
    }
    for (const u8 byte : opcode) {
        code.db(byte);
    }
    s32* const displacement = const_cast<s32*>(code.getCurr<const s32*>());
    code.dd(0);
    return displacement;
}

void EmitX64::EmitLinkedJump(std::initializer_list<u8> opcode, const IR::LocationDescriptor& target_desc) {
    s32* const displacement = EmitPatchable(opcode);
    AddLink(target_desc, displacement);
    if (const auto block = GetBasicBlock(target_desc)) {
        StoreDisplacement(displacement, block->entrypoint);
    }
}
void EmitX64::ClearCache() {
    block_descriptors.clear();
    first_links.clear();
    links.clear();

    PerfMapClear();
}

void EmitX64::InvalidateBasicBlocks(const tsl::robin_set<IR::LocationDescriptor>& locations) {
    code.EnableWriting();
    SCOPE_EXIT {
        code.DisableWriting();
    };

    for (const auto& descriptor : locations) {
        const auto it = block_descriptors.find(descriptor);
        if (it == block_descriptors.end()) {
            continue;
        }

        Patch(descriptor, nullptr);

        block_descriptors.erase(it);
    }
}

}  // namespace Dynarmic::Backend::X64
