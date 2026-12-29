/* This file is part of the dynarmic project.
 * Copyright (c) 2016 MerryMage
 * SPDX-License-Identifier: 0BSD
 */

#include "dynarmic/backend/x64/a64_emit_x64.h"

#include <cstring>

#include <fmt/format.h>
#include <fmt/ostream.h>
#include <mcl/assert.hpp>
#include <mcl/scope_exit.hpp>
#include <mcl/stdint.hpp>
#include <mcl/type_traits/integer_of_size.hpp>

#include "dynarmic/backend/x64/a64_jitstate.h"
#include "dynarmic/backend/x64/abi.h"
#include "dynarmic/backend/x64/block_of_code.h"
#include "dynarmic/backend/x64/devirtualize.h"
#include "dynarmic/backend/x64/emit_x64.h"
#include "dynarmic/backend/x64/nzcv_util.h"
#include "dynarmic/backend/x64/perf_map.h"
#include "dynarmic/backend/x64/stack_layout.h"
#include "dynarmic/frontend/A64/a64_location_descriptor.h"
#include "dynarmic/frontend/A64/a64_types.h"
#include "dynarmic/ir/basic_block.h"
#include "dynarmic/ir/cond.h"
#include "dynarmic/ir/microinstruction.h"
#include "dynarmic/ir/opcodes.h"

// TODO: Have ARM flags in host flags and not have them use up GPR registers unless necessary.
// TODO: Actually implement that proper instruction selector you've always wanted to sweetheart.

namespace Dynarmic::Backend::X64 {

using namespace Xbyak::util;

A64EmitContext::A64EmitContext(const A64::UserConfig& conf, RegAlloc& reg_alloc, IR::Block& block)
        : EmitContext(reg_alloc, block), conf(conf) {}

A64::LocationDescriptor A64EmitContext::Location() const {
    return A64::LocationDescriptor{block.Location()};
}

bool A64EmitContext::IsSingleStep() const {
    return Location().SingleStepping();
}

FP::FPCR A64EmitContext::FPCR(bool fpcr_controlled) const {
    return fpcr_controlled ? Location().FPCR() : Location().FPCR().ASIMDStandardValue();
}

A64EmitX64::A64EmitX64(BlockOfCode& code, A64::UserConfig conf)
        : EmitX64(code), conf(conf) {
    GenMemory128Accessors();
    GenFastmemFallbacks();
    GenTerminalHandlers();
    code.PreludeComplete();
}

A64EmitX64::~A64EmitX64() = default;

A64EmitX64::BlockDescriptor A64EmitX64::Emit(IR::Block& block) {
    if (conf.very_verbose_debugging_output) {
        std::puts(IR::DumpBlock(block).c_str());
    }

    code.EnableWriting();
    SCOPE_EXIT {
        code.DisableWriting();
    };

    const std::vector<HostLoc> gpr_order = [this] {
        std::vector<HostLoc> gprs{any_gpr};
        if (conf.page_table) {
            gprs.erase(std::find(gprs.begin(), gprs.end(), HostLoc::R14));
        }
        if (conf.fastmem_pointer) {
            gprs.erase(std::find(gprs.begin(), gprs.end(), HostLoc::R13));
        }
        return gprs;
    }();

    RegAlloc reg_alloc{code, gpr_order, any_xmm};
    A64EmitContext ctx{conf, reg_alloc, block};

    // Start emitting. There is far more code than the caches hold: close together is better than aligned.
    while ((code.getCurr<uintptr_t>() + 1) % 4 != 0) {
        code.int3();
    }
    code.pop(rcx);  // for those who call the block
    const u8* const entrypoint = code.getCurr();

    ASSERT(block.GetCondition() == IR::Cond::AL);

    last_inst = block.empty() ? nullptr : &block.back();
    last_nzcv.reset();
    last_check_bit.reset();
    last_check_condition.reset();
    return_point.reset();

    for (auto iter = block.begin(); iter != block.end(); ++iter) {
        IR::Inst* inst = &*iter;

        if (EmitLastCheck(ctx, inst)) {
            break;
        }
        ctx.keeps_host_flags = false;

        // Call the relevant Emit* member function.
        switch (inst->GetOpcode()) {
#define OPCODE(name, type, ...)            \
    case IR::Opcode::name:                 \
        A64EmitX64::Emit##name(ctx, inst); \
        break;
#define A32OPC(...)
#define A64OPC(name, type, ...)               \
    case IR::Opcode::A64##name:               \
        A64EmitX64::EmitA64##name(ctx, inst); \
        break;
#include "dynarmic/ir/opcodes.inc"
#undef OPCODE
#undef A32OPC
#undef A64OPC

        default:
            ASSERT_MSG(false, "Invalid opcode: {}", inst->GetOpcode());
            break;
        }

        ctx.reg_alloc.EndOfAllocScope();
        if (!ctx.keeps_host_flags) {
            ctx.host_flags = nullptr;
        }
        ctx.reg_alloc.KeepFlags(ctx.host_flags != nullptr);

        if (conf.very_verbose_debugging_output) {
            EmitVerboseDebuggingOutput(reg_alloc);
        }
    }

    reg_alloc.AssertNoMoreUses();
    last_flags_in_host = ctx.HostHasFlags() && !conf.enable_cycle_counting;

    if (conf.enable_cycle_counting) {
        EmitAddCycles(block.CycleCount());
    }
    if (return_point) {
        EmitCallTerminal(block.GetTerminal(), ctx.Location().SetSingleStepping(false), ctx.IsSingleStep());
    } else {
        EmitX64::EmitTerminal(block.GetTerminal(), ctx.Location().SetSingleStepping(false), ctx.IsSingleStep());
    }

    for (auto& deferred_emit : ctx.deferred_emits) {
        deferred_emit();
    }

    const size_t size = static_cast<size_t>(code.getCurr() - entrypoint);

    const A64::LocationDescriptor descriptor{block.Location()};
    const A64::LocationDescriptor end_location{block.EndLocation()};

    if (!code.shared) {
        const auto range = boost::icl::discrete_interval<u64>::closed(descriptor.PC(), end_location.PC() - 1);
        block_ranges.AddRange(range, descriptor);
    }

    return RegisterBlock(descriptor, entrypoint, size);
}

void A64EmitX64::ClearCache() {
    EmitX64::ClearCache();
    block_ranges.ClearCache();
    fastmem_accesses.clear();
}

bool A64EmitX64::HasCodeIn(const boost::icl::discrete_interval<u64>& range) const {
    return block_ranges.Intersects(range);
}

void A64EmitX64::InvalidateCacheRanges(const boost::icl::interval_set<u64>& ranges) {
    InvalidateBasicBlocks(block_ranges.InvalidateRanges(ranges));
}

void A64EmitX64::GenTerminalHandlers() {
    // PC ends up in rbp, location_descriptor ends up in rbx
    const auto calculate_location_descriptor = [this] {
        // This calculation has to match up with A64::LocationDescriptor::UniqueHash
        // TODO: Optimization is available here based on known state of fpcr.
        code.mov(rbp, qword[r15 + JIT_STATE_OFFSET(A64JitState, pc)]);
        code.mov(rcx, A64::LocationDescriptor::pc_mask);
        code.and_(rcx, rbp);
        code.mov(ebx, dword[r15 + JIT_STATE_OFFSET(A64JitState, fpcr)]);
        code.and_(ebx, A64::LocationDescriptor::fpcr_mask);
        code.shl(rbx, A64::LocationDescriptor::fpcr_shift);
        code.or_(rbx, rcx);
    };

    code.align();
    leave_unlinked = code.getCurr<const void*>();
    code.pop(rax);
    code.mov(rax, qword[rax]);
    code.mov(qword[r15 + JIT_STATE_OFFSET(A64JitState, pc)], rax);
    code.ReturnFromRunCode();

    code.align();
    leave_uncalled = code.getCurr<const void*>();
    code.pop(rax);
    code.mov(rax, qword[rax + called_offset]);
    code.mov(qword[r15 + JIT_STATE_OFFSET(A64JitState, pc)], rax);
    code.ReturnFromRunCode();

    Xbyak::Label fast_dispatch_cache_miss, rsb_cache_miss;

    code.align();
    terminal_handler_pop_rsb_hint = code.getCurr<const void*>();
    code.cmp(dword[r15 + JIT_STATE_OFFSET(A64JitState, halt_reason)], 0);
    code.jne(code.GetForceReturnFromRunCodeAddress());
    calculate_location_descriptor();
    code.mov(eax, dword[r15 + JIT_STATE_OFFSET(A64JitState, rsb_ptr)]);
    code.sub(eax, 1);
    code.and_(eax, u32(A64JitState::RSBPtrMask));
    code.mov(dword[r15 + JIT_STATE_OFFSET(A64JitState, rsb_ptr)], eax);
    code.cmp(rbx, qword[r15 + JIT_STATE_OFFSET(A64JitState, rsb_location_descriptors) + rax * sizeof(u64)]);
    Xbyak::Label other_return, after_return;
    code.jne(other_return);
    code.push(qword[r15 + JIT_STATE_OFFSET(A64JitState, rsb_codeptrs) + rax * sizeof(u64)]);
    code.ret();
    code.L(other_return);
    // A return all the same: what the host foresees for the ones after it stays right.
    code.lea(rax, ptr[rip + after_return]);
    code.push(rax);
    code.ret();
    code.L(after_return);
    if (conf.HasOptimization(OptimizationFlag::FastDispatch)) {
        code.jmp(rsb_cache_miss, code.T_NEAR);
    } else {
        code.jmp(code.GetReturnFromRunCodeAddress());
    }
    PerfMapRegister(terminal_handler_pop_rsb_hint, code.getCurr(), "a64_terminal_handler_pop_rsb_hint");

    if (conf.HasOptimization(OptimizationFlag::FastDispatch)) {
        code.align();
        called_fast_dispatch = code.getCurr<const void*>();
        code.pop(rcx);
        terminal_handler_fast_dispatch_hint = code.getCurr<const void*>();
        code.cmp(dword[r15 + JIT_STATE_OFFSET(A64JitState, halt_reason)], 0);
        code.jne(code.GetForceReturnFromRunCodeAddress());
        calculate_location_descriptor();
        code.L(rsb_cache_miss);
        code.mov(r12, qword[r15 + JIT_STATE_OFFSET(A64JitState, fast_dispatch_table)]);
        code.mov(rbp, rbx);
        if (code.HasHostFeature(HostFeature::SSE42)) {
            code.crc32(rbp, r12);
        }
        code.and_(ebp, A64JitState::fast_dispatch_table_mask);
        code.lea(rbp, ptr[r12 + rbp]);
        code.cmp(rbx, qword[rbp + offsetof(FastDispatchEntry, location_descriptor)]);
        code.jne(fast_dispatch_cache_miss);
        code.jmp(ptr[rbp + offsetof(FastDispatchEntry, code_ptr)]);
        code.L(fast_dispatch_cache_miss);
        code.mov(qword[rbp + offsetof(FastDispatchEntry, location_descriptor)], rbx);
        code.LookupBlock();
        code.mov(ptr[rbp + offsetof(FastDispatchEntry, code_ptr)], rax);
        code.jmp(rax);
        PerfMapRegister(terminal_handler_fast_dispatch_hint, code.getCurr(), "a64_terminal_handler_fast_dispatch_hint");
    }
}

void A64EmitX64::EmitPushRSB(EmitContext& ctx, IR::Inst* inst) {
    if (!conf.HasOptimization(OptimizationFlag::ReturnStackBuffer)) {
        return;
    }

    auto args = ctx.reg_alloc.GetArgumentInfo(inst);
    const Xbyak::Reg64 value = ctx.reg_alloc.ScratchGpr();
    const Xbyak::Reg64 index = ctx.reg_alloc.ScratchGpr();

    ASSERT(!return_point);
    return_point.emplace(ReturnPoint{IR::LocationDescriptor{args[0].GetImmediateU64()}, {}});

    code.mov(index.cvt32(), dword[r15 + JIT_STATE_OFFSET(A64JitState, rsb_ptr)]);
    const auto is_in_x30 = [&] {
        for (auto before = IR::Block::iterator(*inst); before != ctx.block.begin();) {
            --before;
            if (before->GetOpcode() == IR::Opcode::A64SetX && before->GetArg(0).GetA64RegRef() == A64::Reg::R30) {
                return before->GetArg(1).IsImmediate() && before->GetArg(1).GetU64() == return_point->location.Value();
            }
        }
        return false;
    };
    if (is_in_x30()) {
        code.mov(value, qword[r15 + A64JitState::OffsetOfReg(30)]);  // shorter
    } else {
        code.mov(value, return_point->location.Value());
    }
    code.mov(qword[r15 + index * 8 + JIT_STATE_OFFSET(A64JitState, rsb_location_descriptors)], value);
    code.lea(value, ptr[rip + return_point->code]);
    code.mov(qword[r15 + index * 8 + JIT_STATE_OFFSET(A64JitState, rsb_codeptrs)], value);
    code.add(index.cvt32(), 1);
    code.and_(index.cvt32(), u32(A64JitState::RSBPtrMask));
    code.mov(dword[r15 + JIT_STATE_OFFSET(A64JitState, rsb_ptr)], index.cvt32());
}

void A64EmitX64::EmitCallTerminal(const IR::Terminal& terminal, IR::LocationDescriptor initial_location, bool is_single_step) {
    const auto emit_return_point = [this] {
        code.L(return_point->code);
        EmitExit({0xE9}, return_point->location);  // jmp
    };

    if (called_fast_dispatch && !is_single_step && boost::get<IR::Term::FastDispatchHint>(&terminal)) {
        code.call(called_fast_dispatch);
        emit_return_point();
        return;
    }
    const auto* const direct = boost::get<IR::Term::LinkBlock>(&terminal);
    if (direct && conf.HasOptimization(OptimizationFlag::BlockLinking) && !conf.enable_cycle_counting && !is_single_step) {
        // As for a jump: only going back asks whether to stop.
        const bool back = A64::LocationDescriptor{direct->next}.PC() <= A64::LocationDescriptor{initial_location}.PC();
        const auto block = GetBasicBlock(direct->next);
        if (code.shared) {
            if (back) {
                code.cmp(dword[r15 + JIT_STATE_OFFSET(A64JitState, halt_reason)], 0);
                const u8* const exit = MakeColdExit(direct->next);
                code.db(0x0F);  // jne
                code.db(0x85);
                code.dd(static_cast<u32>(exit - (code.getCurr<const u8*>() + sizeof(s32))));
            }
            s32* const displacement = EmitPatchable({0xE8});  // call
            StoreDisplacement(displacement, block ? static_cast<const u8*>(block->entrypoint) - 1 : MakeColdExit(direct->next, true));
            AddLink(direct->next, displacement);
            emit_return_point();
            return;
        }
        Xbyak::Label stop;
        if (back) {
            code.cmp(dword[r15 + JIT_STATE_OFFSET(A64JitState, halt_reason)], 0);
            code.jne(stop);
        }
        while ((code.getCurr<uintptr_t>() + 5) % 8 != 0) {
            code.nop();  // for called_offset to be always the same
        }
        s32* const displacement = EmitPatchable({0xE8});  // call
        SetLink(static_cast<u32>(reinterpret_cast<u8*>(displacement) - code.getCode<u8*>()), block ? block->entrypoint : nullptr);
        AddLink(direct->next, displacement);
        const u8* const return_address = code.getCurr();
        emit_return_point();
        ASSERT(code.getCurr() == return_address + called_offset);
        code.dq(A64::LocationDescriptor{direct->next}.PC());
        if (back) {
            code.L(stop);
            EmitLeaveUnlinked(direct->next);
        }
        return;
    }
    Xbyak::Label called;
    code.call(called);
    emit_return_point();
    code.L(called);
    code.pop(rcx);  // nothing of the block is in a register any more
    EmitTerminal(terminal, initial_location, is_single_step);
}

bool A64EmitX64::EmitLastCheck(A64EmitContext& ctx, IR::Inst* inst) {
    if (last_inst->GetOpcode() != IR::Opcode::A64SetCheckBit || last_inst->GetArg(0).IsImmediate() || last_inst->GetArg(0).GetInst() != inst
        || inst->UseCount() != 1 || &*std::next(IR::Block::iterator(*inst)) != last_inst || conf.enable_cycle_counting
        || inst->HasAssociatedPseudoOperation()) {
        return false;
    }
    const IR::Terminal terminal = ctx.block.GetTerminal();
    if (!boost::get<IR::Term::CheckBit>(&terminal)) {
        return false;
    }
    const auto op = inst->GetOpcode();
    if (op != IR::Opcode::IsZero32 && op != IR::Opcode::IsZero64 && op != IR::Opcode::TestBit) {
        return false;
    }
    auto args = ctx.reg_alloc.GetArgumentInfo(inst);
    const Xbyak::Reg64 value = ctx.reg_alloc.UseGpr(args[0]);
    if (op == IR::Opcode::TestBit) {
        const u8 bit = args[1].GetImmediateU8();
        if (bit < 32) {
            code.bt(value.cvt32(), bit);
        } else {
            code.bt(value, bit);
        }
        last_check_condition = 0x2;  // carry
    } else {
        const Xbyak::Reg tested = value.changeBit(op == IR::Opcode::IsZero32 ? 32 : 64);
        code.test(tested, tested);
        last_check_condition = 0x4;  // zero
    }
    ctx.reg_alloc.EndOfAllocScope();
    return true;
}

void A64EmitX64::EmitA64SetCheckBit(A64EmitContext& ctx, IR::Inst* inst) {
    auto args = ctx.reg_alloc.GetArgumentInfo(inst);
    const Xbyak::Reg8 to_store = ctx.reg_alloc.UseGpr(args[0]).cvt8();
    if (inst == last_inst) {
        last_check_bit = to_store;
        return;
    }
    code.mov(code.byte[rsp + ABI_SHADOW_SPACE + offsetof(StackLayout, check_bit)], to_store);
}

void A64EmitX64::EmitA64GetCFlag(A64EmitContext& ctx, IR::Inst* inst) {
    const Xbyak::Reg32 result = ctx.reg_alloc.ScratchGpr().cvt32();
    code.mov(result, dword[r15 + JIT_STATE_OFFSET(A64JitState, cpsr_nzcv)]);
    code.shr(result, NZCV::x64_c_flag_bit);
    code.and_(result, 1);
    ctx.reg_alloc.DefineValue(inst, result);
}

void A64EmitX64::EmitA64GetNZCVRaw(A64EmitContext& ctx, IR::Inst* inst) {
    const Xbyak::Reg32 nzcv_raw = ctx.reg_alloc.ScratchGpr().cvt32();

    code.mov(nzcv_raw, dword[r15 + JIT_STATE_OFFSET(A64JitState, cpsr_nzcv)]);

    if (code.HasHostFeature(HostFeature::FastBMI2)) {
        const Xbyak::Reg32 tmp = ctx.reg_alloc.ScratchGpr().cvt32();
        code.mov(tmp, NZCV::x64_mask);
        code.pext(nzcv_raw, nzcv_raw, tmp);
        code.shl(nzcv_raw, 28);
    } else {
        code.and_(nzcv_raw, NZCV::x64_mask);
        code.imul(nzcv_raw, nzcv_raw, NZCV::from_x64_multiplier);
        code.and_(nzcv_raw, NZCV::arm_mask);
    }

    ctx.reg_alloc.DefineValue(inst, nzcv_raw);
}

void A64EmitX64::EmitA64SetNZCVRaw(A64EmitContext& ctx, IR::Inst* inst) {
    auto args = ctx.reg_alloc.GetArgumentInfo(inst);
    const Xbyak::Reg32 nzcv_raw = ctx.reg_alloc.UseScratchGpr(args[0]).cvt32();

    code.shr(nzcv_raw, 28);
    if (code.HasHostFeature(HostFeature::FastBMI2)) {
        const Xbyak::Reg32 tmp = ctx.reg_alloc.ScratchGpr().cvt32();
        code.mov(tmp, NZCV::x64_mask);
        code.pdep(nzcv_raw, nzcv_raw, tmp);
    } else {
        code.imul(nzcv_raw, nzcv_raw, NZCV::to_x64_multiplier);
        code.and_(nzcv_raw, NZCV::x64_mask);
    }
    code.mov(dword[r15 + JIT_STATE_OFFSET(A64JitState, cpsr_nzcv)], nzcv_raw);
}

void A64EmitX64::EmitA64SetNZCV(A64EmitContext& ctx, IR::Inst* inst) {
    auto args = ctx.reg_alloc.GetArgumentInfo(inst);
    const Xbyak::Reg32 to_store = ctx.reg_alloc.UseGpr(args[0]).cvt32();
    code.mov(dword[r15 + JIT_STATE_OFFSET(A64JitState, cpsr_nzcv)], to_store);
    if (inst == last_inst) {
        last_nzcv = to_store;
    }
    if (ctx.host_flags && inst->GetArg(0).GetInst() == ctx.host_flags) {
        ctx.host_flags_are_guests = true;
        ctx.keeps_host_flags = true;
    }
}

void A64EmitX64::EmitA64GetW(A64EmitContext& ctx, IR::Inst* inst) {
    ctx.keeps_host_flags = true;
    const A64::Reg reg = inst->GetArg(0).GetA64RegRef();
    const Xbyak::Reg32 result = ctx.reg_alloc.ScratchGpr().cvt32();

    code.mov(result, dword[r15 + A64JitState::OffsetOfReg(static_cast<size_t>(reg))]);
    ctx.reg_alloc.DefineValue(inst, result);
}

void A64EmitX64::EmitA64GetX(A64EmitContext& ctx, IR::Inst* inst) {
    ctx.keeps_host_flags = true;
    const A64::Reg reg = inst->GetArg(0).GetA64RegRef();
    const Xbyak::Reg64 result = ctx.reg_alloc.ScratchGpr();

    code.mov(result, qword[r15 + A64JitState::OffsetOfReg(static_cast<size_t>(reg))]);
    ctx.reg_alloc.DefineValue(inst, result);
}

void A64EmitX64::EmitA64GetS(A64EmitContext& ctx, IR::Inst* inst) {
    ctx.keeps_host_flags = true;
    const A64::Vec vec = inst->GetArg(0).GetA64VecRef();
    const auto addr = qword[r15 + JIT_STATE_OFFSET(A64JitState, vec) + sizeof(u64) * 2 * static_cast<size_t>(vec)];

    const Xbyak::Xmm result = ctx.reg_alloc.ScratchXmm();
    code.movd(result, addr);
    ctx.reg_alloc.DefineValue(inst, result);
}

void A64EmitX64::EmitA64GetD(A64EmitContext& ctx, IR::Inst* inst) {
    ctx.keeps_host_flags = true;
    const A64::Vec vec = inst->GetArg(0).GetA64VecRef();
    const auto addr = qword[r15 + JIT_STATE_OFFSET(A64JitState, vec) + sizeof(u64) * 2 * static_cast<size_t>(vec)];

    const Xbyak::Xmm result = ctx.reg_alloc.ScratchXmm();
    code.movq(result, addr);
    ctx.reg_alloc.DefineValue(inst, result);
}

void A64EmitX64::EmitA64GetQ(A64EmitContext& ctx, IR::Inst* inst) {
    ctx.keeps_host_flags = true;
    const A64::Vec vec = inst->GetArg(0).GetA64VecRef();
    const auto addr = xword[r15 + JIT_STATE_OFFSET(A64JitState, vec) + sizeof(u64) * 2 * static_cast<size_t>(vec)];

    const Xbyak::Xmm result = ctx.reg_alloc.ScratchXmm();
    code.movaps(result, addr);
    ctx.reg_alloc.DefineValue(inst, result);
}

void A64EmitX64::EmitA64GetSP(A64EmitContext& ctx, IR::Inst* inst) {
    ctx.keeps_host_flags = true;
    const Xbyak::Reg64 result = ctx.reg_alloc.ScratchGpr();
    code.mov(result, qword[r15 + JIT_STATE_OFFSET(A64JitState, sp)]);
    ctx.reg_alloc.DefineValue(inst, result);
}

void A64EmitX64::EmitA64GetFPCR(A64EmitContext& ctx, IR::Inst* inst) {
    const Xbyak::Reg32 result = ctx.reg_alloc.ScratchGpr().cvt32();
    code.mov(result, dword[r15 + JIT_STATE_OFFSET(A64JitState, fpcr)]);
    ctx.reg_alloc.DefineValue(inst, result);
}

static u32 GetFPSRImpl(A64JitState* jit_state) {
    return jit_state->GetFpsr();
}

void A64EmitX64::EmitA64GetFPSR(A64EmitContext& ctx, IR::Inst* inst) {
    ctx.reg_alloc.HostCall(inst);
    code.lea(code.ABI_PARAM1, ptr[r15 - A64JitState::base_offset]);
    code.stmxcsr(code.dword[code.r15 + JIT_STATE_OFFSET(A64JitState, guest_MXCSR)]);
    code.CallFunction(GetFPSRImpl);
}

void A64EmitX64::EmitA64SetW(A64EmitContext& ctx, IR::Inst* inst) {
    auto args = ctx.reg_alloc.GetArgumentInfo(inst);
    const A64::Reg reg = inst->GetArg(0).GetA64RegRef();
    const auto addr = qword[r15 + A64JitState::OffsetOfReg(static_cast<size_t>(reg))];
    if (args[1].FitsInImmediateS32()) {
        code.mov(addr, args[1].GetImmediateS32());
    } else {
        ctx.keeps_host_flags = true;
        if (IsZeroExtended(inst->GetArg(1)) && args[1].IsInGpr()) {
            code.mov(addr, ctx.reg_alloc.UseGpr(args[1]));
            return;
        }
        const Xbyak::Reg64 to_store = ctx.reg_alloc.UseScratchGpr(args[1]);
        code.mov(to_store.cvt32(), to_store.cvt32());
        code.mov(addr, to_store);
    }
}

void A64EmitX64::EmitA64SetX(A64EmitContext& ctx, IR::Inst* inst) {
    ctx.keeps_host_flags = true;
    auto args = ctx.reg_alloc.GetArgumentInfo(inst);
    const A64::Reg reg = inst->GetArg(0).GetA64RegRef();
    const auto addr = qword[r15 + A64JitState::OffsetOfReg(static_cast<size_t>(reg))];
    if (args[1].FitsInImmediateS32()) {
        code.mov(addr, args[1].GetImmediateS32());
    } else if (args[1].IsInXmm()) {
        const Xbyak::Xmm to_store = ctx.reg_alloc.UseXmm(args[1]);
        code.movq(addr, to_store);
    } else {
        const Xbyak::Reg64 to_store = ctx.reg_alloc.UseGpr(args[1]);
        code.mov(addr, to_store);
    }
}

void A64EmitX64::EmitA64SetS(A64EmitContext& ctx, IR::Inst* inst) {
    ctx.keeps_host_flags = true;
    auto args = ctx.reg_alloc.GetArgumentInfo(inst);
    const A64::Vec vec = inst->GetArg(0).GetA64VecRef();
    const auto addr = xword[r15 + JIT_STATE_OFFSET(A64JitState, vec) + sizeof(u64) * 2 * static_cast<size_t>(vec)];

    const Xbyak::Xmm to_store = ctx.reg_alloc.UseXmm(args[1]);
    const Xbyak::Xmm tmp = ctx.reg_alloc.ScratchXmm();
    // TODO: Optimize
    code.pxor(tmp, tmp);
    code.movss(tmp, to_store);
    code.movaps(addr, tmp);
}

void A64EmitX64::EmitA64SetD(A64EmitContext& ctx, IR::Inst* inst) {
    ctx.keeps_host_flags = true;
    auto args = ctx.reg_alloc.GetArgumentInfo(inst);
    const A64::Vec vec = inst->GetArg(0).GetA64VecRef();
    const auto addr = xword[r15 + JIT_STATE_OFFSET(A64JitState, vec) + sizeof(u64) * 2 * static_cast<size_t>(vec)];

    const Xbyak::Xmm to_store = ctx.reg_alloc.UseScratchXmm(args[1]);
    code.movq(to_store, to_store);  // TODO: Remove when able
    code.movaps(addr, to_store);
}

void A64EmitX64::EmitA64SetQ(A64EmitContext& ctx, IR::Inst* inst) {
    ctx.keeps_host_flags = true;
    auto args = ctx.reg_alloc.GetArgumentInfo(inst);
    const A64::Vec vec = inst->GetArg(0).GetA64VecRef();
    const auto addr = xword[r15 + JIT_STATE_OFFSET(A64JitState, vec) + sizeof(u64) * 2 * static_cast<size_t>(vec)];

    const Xbyak::Xmm to_store = ctx.reg_alloc.UseXmm(args[1]);
    code.movaps(addr, to_store);
}

void A64EmitX64::EmitA64SetSP(A64EmitContext& ctx, IR::Inst* inst) {
    ctx.keeps_host_flags = true;
    auto args = ctx.reg_alloc.GetArgumentInfo(inst);
    const auto addr = qword[r15 + JIT_STATE_OFFSET(A64JitState, sp)];
    if (args[0].FitsInImmediateS32()) {
        code.mov(addr, args[0].GetImmediateS32());
    } else if (args[0].IsInXmm()) {
        const Xbyak::Xmm to_store = ctx.reg_alloc.UseXmm(args[0]);
        code.movq(addr, to_store);
    } else {
        const Xbyak::Reg64 to_store = ctx.reg_alloc.UseGpr(args[0]);
        code.mov(addr, to_store);
    }
}

static void SetFPCRImpl(A64JitState* jit_state, u32 value) {
    jit_state->SetFpcr(value);
}

void A64EmitX64::EmitA64SetFPCR(A64EmitContext& ctx, IR::Inst* inst) {
    auto args = ctx.reg_alloc.GetArgumentInfo(inst);
    ctx.reg_alloc.HostCall(nullptr, {}, args[0]);
    code.lea(code.ABI_PARAM1, ptr[r15 - A64JitState::base_offset]);
    code.CallFunction(SetFPCRImpl);
    code.ldmxcsr(code.dword[code.r15 + JIT_STATE_OFFSET(A64JitState, guest_MXCSR)]);
}

static void SetFPSRImpl(A64JitState* jit_state, u32 value) {
    jit_state->SetFpsr(value);
}

void A64EmitX64::EmitA64SetFPSR(A64EmitContext& ctx, IR::Inst* inst) {
    auto args = ctx.reg_alloc.GetArgumentInfo(inst);
    ctx.reg_alloc.HostCall(nullptr, {}, args[0]);
    code.lea(code.ABI_PARAM1, ptr[r15 - A64JitState::base_offset]);
    code.CallFunction(SetFPSRImpl);
    code.ldmxcsr(code.dword[code.r15 + JIT_STATE_OFFSET(A64JitState, guest_MXCSR)]);
}

void A64EmitX64::EmitA64SetPC(A64EmitContext& ctx, IR::Inst* inst) {
    ctx.keeps_host_flags = true;
    auto args = ctx.reg_alloc.GetArgumentInfo(inst);
    const auto addr = qword[r15 + JIT_STATE_OFFSET(A64JitState, pc)];
    if (args[0].FitsInImmediateS32()) {
        code.mov(addr, args[0].GetImmediateS32());
    } else if (args[0].IsInXmm()) {
        const Xbyak::Xmm to_store = ctx.reg_alloc.UseXmm(args[0]);
        code.movq(addr, to_store);
    } else {
        const Xbyak::Reg64 to_store = ctx.reg_alloc.UseGpr(args[0]);
        code.mov(addr, to_store);
    }
}

void A64EmitX64::EmitA64CallSupervisor(A64EmitContext& ctx, IR::Inst* inst) {
    ctx.reg_alloc.HostCall(nullptr);
    auto args = ctx.reg_alloc.GetArgumentInfo(inst);
    ASSERT(args[0].IsImmediate());
    const u32 imm = args[0].GetImmediateU32();
    Devirtualize<&A64::UserCallbacks::CallSVC>(conf.callbacks).EmitCall(code, [&](RegList param) {
        code.mov(param[0], imm);
    });
    // The kernel would have to execute ERET to get here, which would clear exclusive state.
    code.mov(code.byte[r15 + JIT_STATE_OFFSET(A64JitState, exclusive_state)], u8(0));
}

void A64EmitX64::EmitA64ExceptionRaised(A64EmitContext& ctx, IR::Inst* inst) {
    ctx.reg_alloc.HostCall(nullptr);
    auto args = ctx.reg_alloc.GetArgumentInfo(inst);
    ASSERT(args[0].IsImmediate() && args[1].IsImmediate());
    const u64 pc = args[0].GetImmediateU64();
    const u64 exception = args[1].GetImmediateU64();
    Devirtualize<&A64::UserCallbacks::ExceptionRaised>(conf.callbacks).EmitCall(code, [&](RegList param) {
        code.mov(param[0], pc);
        code.mov(param[1], exception);
    });
}

void A64EmitX64::EmitA64DataCacheOperationRaised(A64EmitContext& ctx, IR::Inst* inst) {
    auto args = ctx.reg_alloc.GetArgumentInfo(inst);
    ctx.reg_alloc.HostCall(nullptr, {}, args[1], args[2]);
    Devirtualize<&A64::UserCallbacks::DataCacheOperationRaised>(conf.callbacks).EmitCall(code);
}

void A64EmitX64::EmitA64InstructionCacheOperationRaised(A64EmitContext& ctx, IR::Inst* inst) {
    auto args = ctx.reg_alloc.GetArgumentInfo(inst);
    ctx.reg_alloc.HostCall(nullptr, {}, args[0], args[1]);
    Devirtualize<&A64::UserCallbacks::InstructionCacheOperationRaised>(conf.callbacks).EmitCall(code);
}

void A64EmitX64::EmitA64DataSynchronizationBarrier(A64EmitContext&, IR::Inst*) {
    code.mfence();
    code.lfence();
}

void A64EmitX64::EmitA64DataMemoryBarrier(A64EmitContext&, IR::Inst*) {
    code.mfence();
}

void A64EmitX64::EmitA64InstructionSynchronizationBarrier(A64EmitContext& ctx, IR::Inst*) {
    if (!conf.hook_isb) {
        return;
    }

    ctx.reg_alloc.HostCall(nullptr);
    Devirtualize<&A64::UserCallbacks::InstructionSynchronizationBarrierRaised>(conf.callbacks).EmitCall(code);
}

void A64EmitX64::EmitA64GetCNTFRQ(A64EmitContext& ctx, IR::Inst* inst) {
    const Xbyak::Reg32 result = ctx.reg_alloc.ScratchGpr().cvt32();
    code.mov(result, conf.cntfrq_el0);
    ctx.reg_alloc.DefineValue(inst, result);
}

void A64EmitX64::EmitA64GetCNTPCT(A64EmitContext& ctx, IR::Inst* inst) {
    ctx.reg_alloc.HostCall(inst);
    if (!conf.wall_clock_cntpct) {
        code.UpdateTicks();
    }
    Devirtualize<&A64::UserCallbacks::GetCNTPCT>(conf.callbacks).EmitCall(code);
}

void A64EmitX64::EmitA64GetCTR(A64EmitContext& ctx, IR::Inst* inst) {
    const Xbyak::Reg32 result = ctx.reg_alloc.ScratchGpr().cvt32();
    code.mov(result, conf.ctr_el0);
    ctx.reg_alloc.DefineValue(inst, result);
}

void A64EmitX64::EmitA64GetDCZID(A64EmitContext& ctx, IR::Inst* inst) {
    const Xbyak::Reg32 result = ctx.reg_alloc.ScratchGpr().cvt32();
    code.mov(result, conf.dczid_el0);
    ctx.reg_alloc.DefineValue(inst, result);
}

void A64EmitX64::EmitA64GetTPIDR(A64EmitContext& ctx, IR::Inst* inst) {
    const Xbyak::Reg64 result = ctx.reg_alloc.ScratchGpr();
    code.mov(result, qword[r15 + JIT_STATE_OFFSET(A64JitState, tpidr)]);
    ctx.reg_alloc.DefineValue(inst, result);
}

void A64EmitX64::EmitA64GetTPIDRRO(A64EmitContext& ctx, IR::Inst* inst) {
    const Xbyak::Reg64 result = ctx.reg_alloc.ScratchGpr();
    code.mov(result, qword[r15 + JIT_STATE_OFFSET(A64JitState, tpidrro)]);
    ctx.reg_alloc.DefineValue(inst, result);
}

void A64EmitX64::EmitA64SetTPIDR(A64EmitContext& ctx, IR::Inst* inst) {
    auto args = ctx.reg_alloc.GetArgumentInfo(inst);
    const Xbyak::Reg64 value = ctx.reg_alloc.UseGpr(args[0]);
    code.mov(qword[r15 + JIT_STATE_OFFSET(A64JitState, tpidr)], value);
}

std::string A64EmitX64::LocationDescriptorToFriendlyName(const IR::LocationDescriptor& ir_descriptor) const {
    const A64::LocationDescriptor descriptor{ir_descriptor};
    return fmt::format("a64_{:016X}_fpcr{:08X}",
                       descriptor.PC(),
                       descriptor.FPCR().Value());
}

void A64EmitX64::EmitTerminalImpl(IR::Term::Interpret terminal, IR::LocationDescriptor, bool) {
    code.SwitchMxcsrOnExit();
    Devirtualize<&A64::UserCallbacks::InterpreterFallback>(conf.callbacks).EmitCall(code, [&](RegList param) {
        code.mov(param[0], A64::LocationDescriptor{terminal.next}.PC());
        code.mov(qword[r15 + JIT_STATE_OFFSET(A64JitState, pc)], param[0]);
        code.mov(param[1].cvt32(), terminal.num_instructions);
    });
    code.ReturnFromRunCode(true);  // TODO: Check cycles
}

void A64EmitX64::EmitTerminalImpl(IR::Term::ReturnToDispatch, IR::LocationDescriptor, bool) {
    code.ReturnFromRunCode();
}

// To the dispatcher, with the address of the next block.
void A64EmitX64::EmitLeaveUnlinked(IR::LocationDescriptor next) {
    code.call(leave_unlinked);
    code.dq(A64::LocationDescriptor{next}.PC());
}

const u8* A64EmitX64::MakeColdExit(IR::LocationDescriptor next, bool called) {
    const u64 pc = A64::LocationDescriptor{next}.PC();
    cold -= sizeof pc;
    std::memcpy(cold, &pc, sizeof pc);
    const s32 distance = static_cast<s32>(static_cast<const u8*>(leave_unlinked) - cold);
    cold -= sizeof distance;
    std::memcpy(cold, &distance, sizeof distance);
    *--cold = 0xE8;  // call
    if (called) {
        *--cold = 0x59;  // pop rcx
    }
    return cold;
}

void A64EmitX64::EmitExit(std::initializer_list<u8> opcode, IR::LocationDescriptor next, const u8* exit) {
    if (!code.shared) {
        EmitLinkedJump(opcode, next);
        EmitLeaveUnlinked(next);
        return;
    }
    s32* const displacement = EmitPatchable(opcode);
    if (const auto block = GetBasicBlock(next)) {
        StoreDisplacement(displacement, block->entrypoint);  // for good
        return;
    }
    StoreDisplacement(displacement, exit ? exit : MakeColdExit(next));
    AddLink(next, displacement);
}

void A64EmitX64::EmitTerminalImpl(IR::Term::LinkBlock terminal, IR::LocationDescriptor initial_location, bool is_single_step) {
    if (!conf.HasOptimization(OptimizationFlag::BlockLinking) || is_single_step) {
        code.mov(rax, A64::LocationDescriptor{terminal.next}.PC());
        code.mov(qword[r15 + JIT_STATE_OFFSET(A64JitState, pc)], rax);
        code.ReturnFromRunCode();
        return;
    }

    if (conf.enable_cycle_counting) {
        code.cmp(qword[rsp + ABI_SHADOW_SPACE + offsetof(StackLayout, cycles_remaining)], 0);
        EmitExitIf(0xF, terminal.next);  // greater
    } else if (A64::LocationDescriptor{terminal.next}.PC() > A64::LocationDescriptor{initial_location}.PC()) {
        // Nothing runs for long without going back: that and what is not linked ask whether to stop.
        EmitExit({0xE9}, terminal.next);  // jmp
    } else {
        code.cmp(dword[r15 + JIT_STATE_OFFSET(A64JitState, halt_reason)], 0);
        EmitExitIf(0x4, terminal.next);  // zero
    }
}

// Else not linked, or time to stop: the dispatcher knows which.
void A64EmitX64::EmitExitIf(u8 condition_code, IR::LocationDescriptor next) {
    const u8* const exit = code.shared ? MakeColdExit(next) : nullptr;
    EmitExit({0x0F, static_cast<u8>(0x80 | condition_code)}, next, exit);
    if (exit) {
        code.jmp(static_cast<const void*>(exit), code.T_NEAR);
    }
}

void A64EmitX64::EmitTerminalImpl(IR::Term::LinkBlockFast terminal, IR::LocationDescriptor, bool is_single_step) {
    if (!conf.HasOptimization(OptimizationFlag::BlockLinking) || is_single_step) {
        code.mov(rax, A64::LocationDescriptor{terminal.next}.PC());
        code.mov(qword[r15 + JIT_STATE_OFFSET(A64JitState, pc)], rax);
        code.ReturnFromRunCode();
        return;
    }

    EmitExit({0xE9}, terminal.next);  // jmp
}

void A64EmitX64::EmitTerminalImpl(IR::Term::PopRSBHint, IR::LocationDescriptor, bool is_single_step) {
    if (!conf.HasOptimization(OptimizationFlag::ReturnStackBuffer) || is_single_step) {
        code.ReturnFromRunCode();
        return;
    }

    code.jmp(terminal_handler_pop_rsb_hint);
}

void A64EmitX64::EmitTerminalImpl(IR::Term::FastDispatchHint, IR::LocationDescriptor, bool is_single_step) {
    if (!conf.HasOptimization(OptimizationFlag::FastDispatch) || is_single_step) {
        code.ReturnFromRunCode();
        return;
    }

    code.jmp(terminal_handler_fast_dispatch_hint);
}

void A64EmitX64::EmitTerminalImpl(IR::Term::If terminal, IR::LocationDescriptor initial_location, bool is_single_step) {
    switch (terminal.if_) {
    case IR::Cond::AL:
    case IR::Cond::NV:
        EmitTerminal(terminal.then_, initial_location, is_single_step);
        break;
    default:
        if (last_flags_in_host) {
            if (terminal.if_ == IR::Cond::HI || terminal.if_ == IR::Cond::LS) {
                code.cmc();
            }
        } else {
            if (!last_nzcv) {
                code.mov(eax, dword[r15 + JIT_STATE_OFFSET(A64JitState, cpsr_nzcv)]);
            } else if (last_nzcv->getIdx() != eax.getIdx()) {
                code.mov(eax, *last_nzcv);
            }
            code.LoadRequiredFlagsForCondFromRax(terminal.if_);
        }
        last_flags_in_host = false;
        last_nzcv.reset();
        EmitBranch(ConditionCode(terminal.if_), terminal.then_, terminal.else_, initial_location, is_single_step);
        break;
    }
}

void A64EmitX64::EmitBranch(u8 condition_code, const IR::Terminal& then_, const IR::Terminal& else_, IR::LocationDescriptor initial_location, bool is_single_step) {
    if (code.shared && conf.HasOptimization(OptimizationFlag::BlockLinking) && !conf.enable_cycle_counting && !is_single_step) {
        // Forward the conditional jump itself leads to the next block.
        const auto leads_forward = [&](const IR::Terminal& terminal) -> const IR::Term::LinkBlock* {
            const auto* const link = boost::get<IR::Term::LinkBlock>(&terminal);
            return link && A64::LocationDescriptor{link->next}.PC() > A64::LocationDescriptor{initial_location}.PC() ? link : nullptr;
        };
        if (const auto* const link = leads_forward(then_)) {
            EmitExit({0x0F, static_cast<u8>(0x80 | condition_code)}, link->next);
            EmitTerminal(else_, initial_location, is_single_step);
            return;
        }
        if (const auto* const link = leads_forward(else_)) {
            EmitExit({0x0F, static_cast<u8>(0x80 | (condition_code ^ 1))}, link->next);
            EmitTerminal(then_, initial_location, is_single_step);
            return;
        }
    }
    code.db(0x0F);
    code.db(0x80 | condition_code);
    code.dd(0);
    u8* const after = const_cast<u8*>(code.getCurr<const u8*>());
    EmitTerminal(else_, initial_location, is_single_step);
    const s32 distance = static_cast<s32>(code.getCurr<const u8*>() - after);
    std::memcpy(after - sizeof distance, &distance, sizeof distance);
    EmitTerminal(then_, initial_location, is_single_step);
}

void A64EmitX64::EmitTerminalImpl(IR::Term::CheckBit terminal, IR::LocationDescriptor initial_location, bool is_single_step) {
    if (last_check_condition) {
        const u8 condition = *std::exchange(last_check_condition, std::nullopt);
        EmitBranch(condition, terminal.then_, terminal.else_, initial_location, is_single_step);
        return;
    }
    if (last_check_bit) {
        code.test(*last_check_bit, *last_check_bit);
        last_check_bit.reset();
    } else {
        code.cmp(code.byte[rsp + ABI_SHADOW_SPACE + offsetof(StackLayout, check_bit)], u8(0));
    }
    EmitBranch(0x5, terminal.then_, terminal.else_, initial_location, is_single_step);  // not zero
}

void A64EmitX64::EmitTerminalImpl(IR::Term::CheckHalt terminal, IR::LocationDescriptor initial_location, bool is_single_step) {
    code.cmp(dword[r15 + JIT_STATE_OFFSET(A64JitState, halt_reason)], 0);
    code.jne(code.GetForceReturnFromRunCodeAddress());
    EmitTerminal(terminal.else_, initial_location, is_single_step);
}

}  // namespace Dynarmic::Backend::X64
