/* This file is part of the dynarmic project.
 * Copyright (c) 2016 MerryMage
 * SPDX-License-Identifier: 0BSD
 */

#pragma once

#include <array>
#include <atomic>

#include <mcl/assert.hpp>
#include <mcl/stdint.hpp>

#include "dynarmic/backend/x64/jitstate_info.h"

#include "dynarmic/backend/x64/nzcv_util.h"
#include "dynarmic/frontend/A64/a64_location_descriptor.h"

namespace Dynarmic::Backend::X64 {

class BlockOfCode;

#ifdef _MSC_VER
#    pragma warning(push)
#    pragma warning(disable : 4324)  // Structure was padded due to alignment specifier
#endif

struct FastDispatchEntry {
    u64 location_descriptor = 0xFFFF'FFFF'FFFF'FFFFull;
    const void* code_ptr = nullptr;
};
static_assert(sizeof(FastDispatchEntry) == 0x10);

struct A64JitState {
    using ProgramCounterType = u64;

    A64JitState() { ResetRSB(); }

    // The first 256 bytes are in reach of short instructions. Apple's programs leave X18 alone, so it
    // gives its place to what is used all the time.
    static constexpr size_t base_offset = 0x80;
    std::array<u64, 18> low_reg{};
    u32 cpsr_nzcv = 0;
    u32 rsb_ptr = 0;
    std::array<u64, 12> high_reg{};  // from X19
    u64 sp = 0;

    u64 pc = 0;
    u64 x18 = 0;

    u64& Reg(size_t index) {
        ASSERT(index < 31);
        return index < 18 ? low_reg[index] : index == 18 ? x18 : high_reg[index - 19];
    }
    static constexpr size_t OffsetOfReg(size_t index);

    u32 GetPstate() const {
        return NZCV::FromX64(cpsr_nzcv);
    }
    void SetPstate(u32 new_pstate) {
        cpsr_nzcv = NZCV::ToX64(new_pstate);
    }

    alignas(16) std::array<u64, 64> vec{};  // Extension registers.

    // For internal use (See: BlockOfCode::RunCode)
    u32 guest_MXCSR = 0x00001f80;
    u32 asimd_MXCSR = 0x00009fc0;
    volatile u32 halt_reason = 0;

    // Exclusive state. A store succeeds if the memory still has the value that was read, and no other
    // exclusive store went there since: a value that was changed and changed back must not pass, or
    // lock-free lists lose their nodes.
    u8 exclusive_state = 0;
    u64 exclusive_address = 0;
    std::array<u64, 2> exclusive_value{};
    std::atomic<u64>* exclusive_version_ptr = nullptr;
    u64 exclusive_version = 0;

    // Of all threads of the process: one version for each 16 bytes, shared by those with the same hash.
    // Odd while an exclusive store is under way.
    std::atomic<u64>* exclusive_versions = nullptr;
    static constexpr size_t exclusive_versions_size = 0x1000;

    u64 fault_address = 0;  // of the access that the memory callbacks are to do

    u64 tpidr = 0;
    u64 tpidrro = 0;

    // Emitted code is shared between threads, but this table is not.
    FastDispatchEntry* fast_dispatch_table = nullptr;

    static constexpr size_t fast_dispatch_table_size = 0x2000;
    static constexpr u32 fast_dispatch_table_mask = (fast_dispatch_table_size - 1) * sizeof(FastDispatchEntry);

    static constexpr size_t RSBSize = 64;  // MUST be a power of 2.
    static constexpr size_t RSBPtrMask = RSBSize - 1;
    std::array<u64, RSBSize> rsb_location_descriptors;
    std::array<u64, RSBSize> rsb_codeptrs;
    void ResetRSB() {
        rsb_location_descriptors.fill(0xFFFFFFFFFFFFFFFFull);
        rsb_codeptrs.fill(0);
    }

    u32 fpsr_exc = 0;
    u32 fpsr_qc = 0;
    u32 fpcr = 0;
    u32 GetFpcr() const;
    u32 GetFpsr() const;
    void SetFpcr(u32 value);
    void SetFpsr(u32 value);

    u64 GetUniqueHash() const noexcept {
        const u64 fpcr_u64 = static_cast<u64>(fpcr & A64::LocationDescriptor::fpcr_mask) << A64::LocationDescriptor::fpcr_shift;
        const u64 pc_u64 = pc & A64::LocationDescriptor::pc_mask;
        return pc_u64 | fpcr_u64;
    }
};
static_assert(offsetof(A64JitState, sp) == 31 * sizeof(u64));

constexpr size_t A64JitState::OffsetOfReg(size_t index) {
    return index == 18 ? JIT_STATE_OFFSET(A64JitState, x18) : index * sizeof(u64) - base_offset;
}

#ifdef _MSC_VER
#    pragma warning(pop)
#endif

using CodePtr = const void*;

}  // namespace Dynarmic::Backend::X64
