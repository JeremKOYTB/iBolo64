/* This file is part of the dynarmic project.
 * Copyright (c) 2016 MerryMage
 * SPDX-License-Identifier: 0BSD
 */

#pragma once

#include <cstddef>

/// From where r15 points to in emitted code: so far behind the start that the most used are near.
#define JIT_STATE_OFFSET(type, member) (offsetof(type, member) - type::base_offset)

namespace Dynarmic::Backend::X64 {

struct JitStateInfo {
    template<typename JitStateType>
    JitStateInfo(const JitStateType&)
            : base_offset(JitStateType::base_offset)
            , offsetof_guest_MXCSR(JIT_STATE_OFFSET(JitStateType, guest_MXCSR))
            , offsetof_asimd_MXCSR(JIT_STATE_OFFSET(JitStateType, asimd_MXCSR))
            , offsetof_rsb_ptr(JIT_STATE_OFFSET(JitStateType, rsb_ptr))
            , rsb_ptr_mask(JitStateType::RSBPtrMask)
            , offsetof_rsb_location_descriptors(JIT_STATE_OFFSET(JitStateType, rsb_location_descriptors))
            , offsetof_rsb_codeptrs(JIT_STATE_OFFSET(JitStateType, rsb_codeptrs))
            , offsetof_cpsr_nzcv(JIT_STATE_OFFSET(JitStateType, cpsr_nzcv))
            , offsetof_fpsr_exc(JIT_STATE_OFFSET(JitStateType, fpsr_exc))
            , offsetof_fpsr_qc(JIT_STATE_OFFSET(JitStateType, fpsr_qc))
            , offsetof_halt_reason(JIT_STATE_OFFSET(JitStateType, halt_reason)) {}

    const size_t base_offset;
    const size_t offsetof_guest_MXCSR;
    const size_t offsetof_asimd_MXCSR;
    const size_t offsetof_rsb_ptr;
    const size_t rsb_ptr_mask;
    const size_t offsetof_rsb_location_descriptors;
    const size_t offsetof_rsb_codeptrs;
    const size_t offsetof_cpsr_nzcv;
    const size_t offsetof_fpsr_exc;
    const size_t offsetof_fpsr_qc;
    const size_t offsetof_halt_reason;
};

}  // namespace Dynarmic::Backend::X64
