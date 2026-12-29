/* This file is part of the dynarmic project.
 * Copyright (c) 2016 MerryMage
 * SPDX-License-Identifier: 0BSD
 */

#pragma once

#include <array>
#include <deque>
#include <functional>
#include <initializer_list>
#include <memory>
#include <optional>
#include <string>
#include <type_traits>
#include <utility>
#include <vector>

#include <mcl/bitsizeof.hpp>
#include <tsl/robin_map.h>
#include <tsl/robin_set.h>
#include <xbyak/xbyak.h>
#include <xbyak/xbyak_util.h>

#include "dynarmic/backend/exception_handler.h"
#include "dynarmic/backend/x64/reg_alloc.h"
#include "dynarmic/backend/x64/shared_code.h"
#include "dynarmic/common/fp/fpcr.h"
#include "dynarmic/ir/location_descriptor.h"
#include "dynarmic/ir/terminal.h"

namespace Dynarmic::IR {
class Block;
class Inst;
}  // namespace Dynarmic::IR

namespace Dynarmic {
enum class OptimizationFlag : u32;
}  // namespace Dynarmic

namespace Dynarmic::Backend::X64 {

class BlockOfCode;

using A64FullVectorWidth = std::integral_constant<size_t, 128>;

// Array alias that always sizes itself according to the given type T
// relative to the size of a vector register. e.g. T = u32 would result
// in a std::array<u32, 4>.
template<typename T>
using VectorArray = std::array<T, A64FullVectorWidth::value / mcl::bitsizeof<T>>;

template<typename T>
using HalfVectorArray = std::array<T, A64FullVectorWidth::value / mcl::bitsizeof<T> / 2>;

struct EmitContext {
    EmitContext(RegAlloc& reg_alloc, IR::Block& block);
    virtual ~EmitContext();

    void EraseInstruction(IR::Inst* inst);

    virtual FP::FPCR FPCR(bool fpcr_controlled = true) const = 0;

    virtual bool HasOptimization(OptimizationFlag flag) const = 0;

    /// Whether the condition flags of the guest are in the flags of the host too.
    bool HostHasFlags() const { return host_flags && host_flags_are_guests; }
    /// The flags of the host are now these.
    void SetHostFlags(const IR::Inst* nzcv) {
        host_flags = nzcv;
        host_flags_are_guests = false;
        keeps_host_flags = true;
    }

    RegAlloc& reg_alloc;
    IR::Block& block;

    const IR::Inst* host_flags = nullptr;
    bool host_flags_are_guests = false;
    bool keeps_host_flags = false;  // the instruction being emitted, if it says so

    std::vector<std::function<void()>> deferred_emits;
};

using SharedLabel = std::shared_ptr<Xbyak::Label>;

inline SharedLabel GenSharedLabel() {
    return std::make_shared<Xbyak::Label>();
}

class EmitX64 {
public:
    struct BlockDescriptor {
        CodePtr entrypoint;  // Entrypoint of emitted code
        size_t size;         // Length in bytes of emitted code
    };

    explicit EmitX64(BlockOfCode& code);
    virtual ~EmitX64();

    /// Looks up an emitted host block in the cache.
    std::optional<BlockDescriptor> GetBasicBlock(IR::LocationDescriptor descriptor) const;

    /// Of a block emitted to shared code: links it to the others. With no lock held, so the links
    /// come from TakeSharedLinks().
    void LinkShared(const std::vector<SharedCode::Link>& links);
    void SetCold(u32 offset);
    std::vector<SharedCode::Link> TakeSharedLinks() { return std::exchange(shared_links, {}); }

    /// Of a conditional instruction, for a condition other than AL and NV: the lowest four bits of its opcode.
    static u8 ConditionCode(IR::Cond cond);

    /// Empties the entire cache.
    virtual void ClearCache();

    /// Invalidates a selection of basic blocks.
    void InvalidateBasicBlocks(const tsl::robin_set<IR::LocationDescriptor>& locations);

protected:
    // Microinstruction emitters
#define OPCODE(name, type, ...) void Emit##name(EmitContext& ctx, IR::Inst* inst);
#define A32OPC(...)
#define A64OPC(...)
#include "dynarmic/ir/opcodes.inc"
#undef OPCODE
#undef A32OPC
#undef A64OPC

    // Helpers
    virtual std::string LocationDescriptorToFriendlyName(const IR::LocationDescriptor&) const = 0;
    void EmitAddCycles(size_t cycles);
    /// Whether a register that has the 32-bit value has zeros above it.
    static bool IsZeroExtended(const IR::Value& value);
    /// With `nzcv` the flags are there already, and need not be loaded.
    Xbyak::Label EmitCond(IR::Cond cond, std::optional<Xbyak::Reg32> nzcv = std::nullopt);
    BlockDescriptor RegisterBlock(const IR::LocationDescriptor& location_descriptor, CodePtr entrypoint, size_t size);
    void PushRSBHelper(Xbyak::Reg64 loc_desc_reg, Xbyak::Reg64 index_reg, IR::LocationDescriptor target);

    void EmitVerboseDebuggingOutput(RegAlloc& reg_alloc);

    // Terminal instruction emitters
    void EmitTerminal(IR::Terminal terminal, IR::LocationDescriptor initial_location, bool is_single_step);
    virtual void EmitTerminalImpl(IR::Term::Interpret terminal, IR::LocationDescriptor initial_location, bool is_single_step) = 0;
    virtual void EmitTerminalImpl(IR::Term::ReturnToDispatch terminal, IR::LocationDescriptor initial_location, bool is_single_step) = 0;
    virtual void EmitTerminalImpl(IR::Term::LinkBlock terminal, IR::LocationDescriptor initial_location, bool is_single_step) = 0;
    virtual void EmitTerminalImpl(IR::Term::LinkBlockFast terminal, IR::LocationDescriptor initial_location, bool is_single_step) = 0;
    virtual void EmitTerminalImpl(IR::Term::PopRSBHint terminal, IR::LocationDescriptor initial_location, bool is_single_step) = 0;
    virtual void EmitTerminalImpl(IR::Term::FastDispatchHint terminal, IR::LocationDescriptor initial_location, bool is_single_step) = 0;
    virtual void EmitTerminalImpl(IR::Term::If terminal, IR::LocationDescriptor initial_location, bool is_single_step) = 0;
    virtual void EmitTerminalImpl(IR::Term::CheckBit terminal, IR::LocationDescriptor initial_location, bool is_single_step) = 0;
    virtual void EmitTerminalImpl(IR::Term::CheckHalt terminal, IR::LocationDescriptor initial_location, bool is_single_step) = 0;

    // Patching. Other threads may be executing the code: only 32-bit displacements within 8 aligned
    // bytes change, each with one store.
    struct Link {
        u32 displacement;  // from the start of the code
        u32 next;          // to the same target: one more than its index
    };
    void AddLink(const IR::LocationDescriptor& target_desc, s32* displacement);
    /// What the instruction is tells where it leads. Unlinked, a jump goes to the instruction after it,
    /// `lea rcx` has the dispatcher and a call goes to leave_uncalled. Linked, a call goes to the
    /// instruction before the block, which takes the return address off.
    void SetLink(u32 displacement, CodePtr target_code_ptr);
    static void StoreDisplacement(s32* displacement, CodePtr target);
    void Patch(const IR::LocationDescriptor& target_desc, CodePtr target_code_ptr);
    s32* EmitPatchable(std::initializer_list<u8> opcode);
    void EmitLinkedJump(std::initializer_list<u8> opcode, const IR::LocationDescriptor& target_desc);

    // State. There is some of it for every block, so it is small.
    struct Place {
        u32 offset, size;
    };
    BlockOfCode& code;
    CodePtr leave_uncalled = nullptr;
    ExceptionHandler exception_handler;
    tsl::robin_map<IR::LocationDescriptor, Place> block_descriptors;
    tsl::robin_map<IR::LocationDescriptor, u32> first_links;  // by target
    std::deque<Link> links;
    // Of the block that is being emitted to shared code.
    std::vector<SharedCode::Access> shared_accesses;
    std::vector<SharedCode::Link> shared_links;
    u8* cold = nullptr;  // the start of what hardly ever runs; more goes in front
};

}  // namespace Dynarmic::Backend::X64
