/* This file is part of the dynarmic project.
 * Copyright (c) 2016 MerryMage
 * SPDX-License-Identifier: 0BSD
 */

#pragma once

#include <array>
#include <map>
#include <optional>
#include <tuple>

#include "dynarmic/backend/block_range_information.h"
#include "dynarmic/backend/x64/a64_jitstate.h"
#include "dynarmic/backend/x64/emit_x64.h"
#include "dynarmic/frontend/A64/a64_location_descriptor.h"
#include "dynarmic/interface/A64/a64.h"
#include "dynarmic/interface/A64/config.h"
#include "dynarmic/ir/terminal.h"

namespace Dynarmic::Backend::X64 {

class RegAlloc;

struct A64EmitContext final : public EmitContext {
    A64EmitContext(const A64::UserConfig& conf, RegAlloc& reg_alloc, IR::Block& block);

    A64::LocationDescriptor Location() const;
    bool IsSingleStep() const;
    FP::FPCR FPCR(bool fpcr_controlled = true) const override;

    bool HasOptimization(OptimizationFlag flag) const override {
        return conf.HasOptimization(flag);
    }

    const A64::UserConfig& conf;
};

class A64EmitX64 final : public EmitX64 {
public:
    /// Where to go on after a memory access at rip faulted.
    FakeCall FastmemCallback(u64 rip);
    void SetFastmemCallback(std::function<FakeCall(u64)> cb) { exception_handler.SetFastmemCallback(std::move(cb)); }

    A64EmitX64(BlockOfCode& code, A64::UserConfig conf);
    ~A64EmitX64() override;

    /**
     * Emit host machine code for a basic block with intermediate representation `block`.
     * @note block is modified.
     */
    BlockDescriptor Emit(IR::Block& block);

    void ClearCache() override;

    bool HasCodeIn(const boost::icl::discrete_interval<u64>& range) const;
    void InvalidateCacheRanges(const boost::icl::interval_set<u64>& ranges);

protected:
    const A64::UserConfig conf;
    BlockRangeInformation<u64> block_ranges;

    void (*memory_read_128)();
    void (*memory_write_128)();
    void (*memory_exclusive_write_128)();
    void GenMemory128Accessors();

    std::map<std::tuple<bool, size_t, int, int>, void (*)()> read_fallbacks;
    std::map<std::tuple<bool, size_t, int, int>, void (*)()> write_fallbacks;
    std::map<std::tuple<bool, size_t, int, int>, void (*)()> exclusive_write_fallbacks;
    void GenFastmemFallbacks();
    void (*fastmem_resume)();  // for an access that is then left to the interpreter
    template<std::size_t bitsize>
    void EmitAtomicModify(A64EmitContext& ctx, IR::Inst* inst);
    template<std::size_t bitsize>
    void EmitCompareExchange(A64EmitContext& ctx, IR::Inst* inst);
    void EmitInterpretInstruction(IR::Inst* inst);

    const void* terminal_handler_pop_rsb_hint;
    const void* terminal_handler_fast_dispatch_hint = nullptr;
    const void* called_fast_dispatch = nullptr;  // the same, reached by a call
    void GenTerminalHandlers();
    const void* leave_unlinked;
    void EmitLeaveUnlinked(IR::LocationDescriptor next);
    /// For shared code: the same, away from the block. It gives where. `called`: a call leads there.
    const u8* MakeColdExit(IR::LocationDescriptor next, bool called = false);
    /// The jump, and where it goes until it is linked. That is `exit`, if there is one.
    void EmitExit(std::initializer_list<u8> opcode, IR::LocationDescriptor next, const u8* exit = nullptr);
    void EmitExitIf(u8 condition_code, IR::LocationDescriptor next);
    /// With the condition in the flags.
    void EmitBranch(u8 condition_code, const IR::Terminal& then_, const IR::Terminal& else_, IR::LocationDescriptor initial_location, bool is_single_step);
    // From the return point of a call to the address of what it calls.
    static constexpr size_t called_offset = 18;

    // Of the block being emitted: what its terminal needs, if the last instruction gave it.
    const IR::Inst* last_inst = nullptr;
    std::optional<Xbyak::Reg32> last_nzcv;
    std::optional<Xbyak::Reg8> last_check_bit;
    // The same without a register: it is set when this condition holds for the flags of the host.
    std::optional<u8> last_check_condition;
    /// Emits the instruction together with the SetCheckBit after it, if that ends the block.
    bool EmitLastCheck(A64EmitContext& ctx, IR::Inst* inst);
    // Of a block that calls: where it goes on, and the code that leads there. The guest's calls and returns
    // are calls and returns of the host too, only so that it foresees where they return to: the address
    // on the host's stack is taken off at once, and put back for the return.
    struct ReturnPoint {
        IR::LocationDescriptor location;
        Xbyak::Label code;
    };
    std::optional<ReturnPoint> return_point;
    bool last_flags_in_host = false;  // those of the guest are in the flags of the host
    void EmitCallTerminal(const IR::Terminal& terminal, IR::LocationDescriptor initial_location, bool is_single_step);

    // Microinstruction emitters
    void EmitPushRSB(EmitContext& ctx, IR::Inst* inst);
#define OPCODE(...)
#define A32OPC(...)
#define A64OPC(name, type, ...) void EmitA64##name(A64EmitContext& ctx, IR::Inst* inst);
#include "dynarmic/ir/opcodes.inc"
#undef OPCODE
#undef A32OPC
#undef A64OPC

    // Helpers
    std::string LocationDescriptorToFriendlyName(const IR::LocationDescriptor&) const override;

    // Fastmem information: offsets from the start of the code, in the order of the accesses
    using FastmemAccess = SharedCode::Access;
    std::deque<FastmemAccess> fastmem_accesses;
    bool ShouldFastmem() const;
    /// The memory access at rip goes on here once the callback has done its work.
    void AddFastmemAccess(CodePtr rip, void (*callback)(), const IR::Inst* inst, u32 address = 0);
    void EmitStorePC(const IR::Inst* inst);

    // Memory access helpers
    void EmitCheckMemoryAbort(A64EmitContext& ctx, IR::Inst* inst, Xbyak::Label* end = nullptr);
    template<std::size_t bitsize, auto callback>
    void EmitMemoryRead(A64EmitContext& ctx, IR::Inst* inst);
    template<std::size_t bitsize, auto callback>
    void EmitMemoryWrite(A64EmitContext& ctx, IR::Inst* inst);
    template<std::size_t bitsize, auto callback>
    void EmitExclusiveReadMemory(A64EmitContext& ctx, IR::Inst* inst);
    template<std::size_t bitsize, auto callback>
    void EmitExclusiveWriteMemory(A64EmitContext& ctx, IR::Inst* inst);
    template<std::size_t bitsize, auto callback>
    void EmitExclusiveReadMemoryInline(A64EmitContext& ctx, IR::Inst* inst);
    template<std::size_t bitsize, auto callback>
    void EmitExclusiveWriteMemoryInline(A64EmitContext& ctx, IR::Inst* inst);

    // Terminal instruction emitters
    void EmitTerminalImpl(IR::Term::Interpret terminal, IR::LocationDescriptor initial_location, bool is_single_step) override;
    void EmitTerminalImpl(IR::Term::ReturnToDispatch terminal, IR::LocationDescriptor initial_location, bool is_single_step) override;
    void EmitTerminalImpl(IR::Term::LinkBlock terminal, IR::LocationDescriptor initial_location, bool is_single_step) override;
    void EmitTerminalImpl(IR::Term::LinkBlockFast terminal, IR::LocationDescriptor initial_location, bool is_single_step) override;
    void EmitTerminalImpl(IR::Term::PopRSBHint terminal, IR::LocationDescriptor initial_location, bool is_single_step) override;
    void EmitTerminalImpl(IR::Term::FastDispatchHint terminal, IR::LocationDescriptor initial_location, bool is_single_step) override;
    void EmitTerminalImpl(IR::Term::If terminal, IR::LocationDescriptor initial_location, bool is_single_step) override;
    void EmitTerminalImpl(IR::Term::CheckBit terminal, IR::LocationDescriptor initial_location, bool is_single_step) override;
    void EmitTerminalImpl(IR::Term::CheckHalt terminal, IR::LocationDescriptor initial_location, bool is_single_step) override;
};

}  // namespace Dynarmic::Backend::X64
