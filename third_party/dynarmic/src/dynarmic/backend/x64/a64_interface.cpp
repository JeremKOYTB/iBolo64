/* This file is part of the dynarmic project.
 * Copyright (c) 2016 MerryMage
 * SPDX-License-Identifier: 0BSD
 */

#include <windows.h>

#include <algorithm>
#include <atomic>
#include <cstring>
#include <memory>
#include <mutex>
#include <optional>
#include <shared_mutex>
#include <utility>
#include <vector>

#include <boost/icl/interval_set.hpp>
#include <mcl/assert.hpp>
#include <mcl/bit_cast.hpp>
#include <mcl/scope_exit.hpp>

#include "dynarmic/backend/x64/a64_emit_x64.h"
#include "dynarmic/backend/x64/a64_jitstate.h"
#include "dynarmic/backend/x64/block_of_code.h"
#include "dynarmic/backend/x64/devirtualize.h"
#include "dynarmic/backend/x64/jitstate_info.h"
#include "dynarmic/backend/x64/shared_code.h"
#include "dynarmic/common/atomic.h"
#include "dynarmic/frontend/A64/translate/a64_translate.h"
#include "dynarmic/interface/A64/a64.h"
#include "dynarmic/ir/basic_block.h"
#include "dynarmic/ir/opt/passes.h"

namespace Dynarmic::A64 {

using namespace Backend::X64;

static RunCodeCallbacks GenRunCodeCallbacks(A64::UserCallbacks* cb, CodePtr (*LookupBlock)(void* lookup_block_arg), void* arg, const A64::UserConfig& conf) {
    return RunCodeCallbacks{
        std::make_unique<ArgCallback>(LookupBlock, reinterpret_cast<u64>(arg)),
        std::make_unique<ArgCallback>(Devirtualize<&A64::UserCallbacks::AddTicks>(cb)),
        std::make_unique<ArgCallback>(Devirtualize<&A64::UserCallbacks::GetTicksRemaining>(cb)),
        conf.enable_cycle_counting,
    };
}

// Whether an address without its tag is that of the host, and R13 has the number of bits to keep.
static bool OnlyDropsTags(const A64::UserConfig& conf, const BlockOfCode& code) {
    return conf.fastmem_pointer && *conf.fastmem_pointer == 0 && conf.silently_mirror_fastmem
        && conf.fastmem_address_space_bits < 64 && code.HasHostFeature(HostFeature::FastBMI2);
}

static std::function<void(BlockOfCode&)> GenRCP(const A64::UserConfig& conf) {
    return [conf](BlockOfCode& code) {
        if (conf.page_table) {
            code.mov(code.r14, mcl::bit_cast<u64>(conf.page_table));
        }
        if (conf.fastmem_pointer) {
            // A base of 0 is not needed: EmitFastmemVAddr then wants the number of address bits here.
            code.mov(code.r13, OnlyDropsTags(conf, code) ? conf.fastmem_address_space_bits : *conf.fastmem_pointer);
        }
    };
}

static Optimization::PolyfillOptions GenPolyfillOptions(const BlockOfCode& code) {
    return Optimization::PolyfillOptions{
        .sha256 = !code.HasHostFeature(HostFeature::SHA),
        .vector_multiply_widen = true,
    };
}

// Threads of the emulated program have one Jit each and share the emitted code: it finds
// everything of its thread through r15. The locks are plain words, so that a process can be
// cloned while no thread is in here.
class Lock {
public:
    void lock() { AcquireSRWLockExclusive(&word); }
    void unlock() { ReleaseSRWLockExclusive(&word); }
    void lock_shared() { AcquireSRWLockShared(&word); }
    void unlock_shared() { ReleaseSRWLockShared(&word); }

private:
    SRWLOCK word = SRWLOCK_INIT;
};

struct CodeCache {
    CodeCache(const UserConfig& conf, CodePtr (*lookup_block)(void*), SharedCode* shared = nullptr)
            : block_of_code(GenRunCodeCallbacks(conf.callbacks, lookup_block, nullptr, conf), JitStateInfo{A64JitState{}}, shared ? SharedCode::total_size : conf.code_cache_size, GenRCP(conf), shared)
            , emitter(block_of_code, conf)
            , polyfill_options(GenPolyfillOptions(block_of_code))
            , only_drops_tags(OnlyDropsTags(conf, block_of_code)) {
        emitter.SetFastmemCallback([this](u64 rip) {
            std::shared_lock guard{lock};
            return emitter.FastmemCallback(rip);
        });
    }

    Lock lock;  // of everything here; not needed to execute the code
    BlockOfCode block_of_code;
    A64EmitX64 emitter;
    const Optimization::PolyfillOptions polyfill_options;
    const bool only_drops_tags;
    std::atomic<u64> invalidations = 0;
};

// A full cache is replaced. It goes away with the last Jit that is still executing in it.
struct CodeCaches {
    Lock lock;
    // For the code that all processes share, or none. Its address gets into that code.
    std::atomic<CodeCache*> shared = nullptr;
    bool shared_tried = false;
    std::shared_ptr<CodeCache> current;
    std::vector<std::weak_ptr<CodeCache>> all;
    std::atomic<u64> generation = 0;

    static CodeCaches& Get() {
        static CodeCaches& instance = *new CodeCaches;
        return instance;
    }
};

alignas(64) static std::array<std::atomic<u64>, A64JitState::exclusive_versions_size> exclusive_versions{};

struct Jit::Impl final {
public:
    explicit Impl(UserConfig conf)
            : conf(conf)
            , fast_dispatch_table(std::make_unique<FastDispatchEntry[]>(A64JitState::fast_dispatch_table_size)) {
        ASSERT(conf.page_table_address_space_bits >= 12 && conf.page_table_address_space_bits <= 64);
        jit_state.fast_dispatch_table = fast_dispatch_table.get();
        jit_state.exclusive_versions = exclusive_versions.data();
    }

    ~Impl() = default;

    HaltReason Run() {
        return Execute([this] {
            // RSB optimization
            const u32 new_rsb_ptr = (jit_state.rsb_ptr - 1) & A64JitState::RSBPtrMask;
            if (jit_state.GetUniqueHash() == jit_state.rsb_location_descriptors[new_rsb_ptr]) {
                jit_state.rsb_ptr = new_rsb_ptr;
                return cache->block_of_code.RunCode(&jit_state, reinterpret_cast<CodePtr>(jit_state.rsb_codeptrs[new_rsb_ptr]));
            }
            const CodePtr block = GetBlock(GetCurrentLocation());
            return cache->block_of_code.RunCode(&jit_state, block);
        });
    }

    HaltReason Step() {
        return Execute([this] {
            const CodePtr block = GetBlock(A64::LocationDescriptor{GetCurrentLocation()}.SetSingleStepping(true));
            return cache->block_of_code.StepCode(&jit_state, block);
        });
    }

    bool TranslateWanted() {
        ASSERT(!is_executing);
        if (!cache) {
            UseCurrentCache();
        }
        std::array<u64, 64> locations;
        const size_t count = SharedCode::Get() ? SharedCode::TakeWanted(locations.data(), locations.size()) : 0;
        for (size_t i = 0; i < count; i++) {
            GetSharedBlock(IR::LocationDescriptor{locations[i]});
        }
        return count != 0;
    }

    void ForgetCode() {
        HaltExecution(HaltReason::CacheInvalidation);
    }

    static bool InvalidateSharedCode(u64 start_address, size_t length) {
        if (length == 0) {
            return false;
        }
        CodeCaches& caches = CodeCaches::Get();
        std::vector<std::shared_ptr<CodeCache>> live;
        {
            std::shared_lock guard{caches.lock};
            for (const auto& entry : caches.all) {
                if (auto cache = entry.lock()) {
                    live.push_back(std::move(cache));
                }
            }
        }
        const auto range = boost::icl::discrete_interval<u64>::closed(start_address, start_address + length - 1);
        bool found = SharedCode::Leave(start_address, start_address + length - 1);
        for (const auto& cache : live) {
            // Whoever is translating code of this range now looks at it again.
            cache->invalidations.fetch_add(1);
            {
                std::shared_lock guard{cache->lock};
                if (!cache->emitter.HasCodeIn(range)) {
                    continue;
                }
            }
            std::unique_lock guard{cache->lock};
            cache->emitter.InvalidateCacheRanges(boost::icl::interval_set<u64>{range});
            found = true;
        }
        return found;
    }
    void Reset() {
        ASSERT(!is_executing);
        jit_state = {};
        jit_state.fast_dispatch_table = fast_dispatch_table.get();
        jit_state.exclusive_versions = exclusive_versions.data();
        ForgetTargets();
    }

    void HaltExecution(HaltReason hr) {
        Atomic::Or(&jit_state.halt_reason, static_cast<u32>(hr));
    }

    void ClearHalt(HaltReason hr) {
        Atomic::And(&jit_state.halt_reason, ~static_cast<u32>(hr));
    }

    u64 GetSP() const {
        return jit_state.sp;
    }

    void SetSP(u64 value) {
        jit_state.sp = value;
    }

    u64 GetPC() const {
        return jit_state.pc;
    }

    void SetPC(u64 value) {
        jit_state.pc = value;
    }

    u64 GetRegister(size_t index) const {
        if (index == 31)
            return GetSP();
        return const_cast<A64JitState&>(jit_state).Reg(index);
    }

    void SetRegister(size_t index, u64 value) {
        if (index == 31)
            return SetSP(value);
        jit_state.Reg(index) = value;
    }

    std::array<u64, 31> GetRegisters() const {
        std::array<u64, 31> ret;
        for (size_t i = 0; i < ret.size(); i++) {
            ret[i] = GetRegister(i);
        }
        return ret;
    }

    void SetRegisters(const std::array<u64, 31>& value) {
        for (size_t i = 0; i < value.size(); i++) {
            SetRegister(i, value[i]);
        }
    }

    Vector GetVector(size_t index) const {
        return {jit_state.vec.at(index * 2), jit_state.vec.at(index * 2 + 1)};
    }

    void SetVector(size_t index, Vector value) {
        jit_state.vec.at(index * 2) = value[0];
        jit_state.vec.at(index * 2 + 1) = value[1];
    }

    std::array<Vector, 32> GetVectors() const {
        std::array<Vector, 32> ret;
        static_assert(sizeof(ret) == sizeof(jit_state.vec));
        std::memcpy(ret.data(), jit_state.vec.data(), sizeof(jit_state.vec));
        return ret;
    }

    void SetVectors(const std::array<Vector, 32>& value) {
        static_assert(sizeof(value) == sizeof(jit_state.vec));
        std::memcpy(jit_state.vec.data(), value.data(), sizeof(jit_state.vec));
    }

    u32 GetFpcr() const {
        return jit_state.GetFpcr();
    }

    void SetFpcr(u32 value) {
        jit_state.SetFpcr(value);
    }

    u32 GetFpsr() const {
        return jit_state.GetFpsr();
    }

    void SetFpsr(u32 value) {
        jit_state.SetFpsr(value);
    }

    u32 GetPstate() const {
        return jit_state.GetPstate();
    }

    void SetPstate(u32 value) {
        jit_state.SetPstate(value);
    }

    void ClearExclusiveState() {
        jit_state.exclusive_state = 0;
    }

    u64 GetTPIDR() const { return jit_state.tpidr; }
    void SetTPIDR(u64 value) { jit_state.tpidr = value; }
    u64 GetTPIDRRO() const { return jit_state.tpidrro; }
    void SetTPIDRRO(u64 value) { jit_state.tpidrro = value; }

    bool IsExecuting() const {
        return is_executing;
    }

private:
    static CodePtr LookupBlock(void*) {
        return executing->GetBlock(executing->GetCurrentLocation());
    }

    IR::LocationDescriptor GetCurrentLocation() const {
        return IR::LocationDescriptor{jit_state.GetUniqueHash()};
    }

    template<typename Function>
    HaltReason Execute(Function run) {
        ASSERT(!is_executing);
        if (!cache || generation != CodeCaches::Get().generation.load() || !left.empty()) {
            UseCurrentCache();
            left.clear();
        }
        if (Has(static_cast<HaltReason>(Atomic::Load(&jit_state.halt_reason)), HaltReason::CacheInvalidation)) {
            ClearHalt(HaltReason::CacheInvalidation);
            ForgetTargets();
        }

        is_executing = true;
        executing = this;
        SCOPE_EXIT {
            this->is_executing = false;
        };

        const HaltReason hr = run();
        if (Has(hr, HaltReason::CacheInvalidation)) {
            ForgetTargets();
        }
        return hr;
    }

    // Drops this thread's own pointers to emitted code.
    void ForgetTargets() {
        jit_state.ResetRSB();
        std::fill_n(fast_dispatch_table.get(), A64JitState::fast_dispatch_table_size, FastDispatchEntry{});
    }

    void UseCurrentCache() {
        CodeCaches& caches = CodeCaches::Get();
        std::unique_lock guard{caches.lock};
        if (!caches.current) {
            Replace(caches);
        }
        if (!caches.shared_tried) {
            caches.shared_tried = true;
            caches.shared = MakeSharedCache();
        }
        cache = caches.current;
        generation = caches.generation.load();
        ForgetTargets();
    }

    void Replace(CodeCaches& caches) {
        std::erase_if(caches.all, [](const auto& entry) { return entry.expired(); });
        caches.current = std::make_shared<CodeCache>(conf, &LookupBlock);
        caches.all.push_back(caches.current);
        caches.generation.fetch_add(1);
    }

    CodeCache* MakeSharedCache() const {
        SharedCode* const shared = SharedCode::Get();
        if (!shared) {
            return nullptr;
        }
        alignas(CodeCache) static std::byte storage[sizeof(CodeCache)];
        CodeCache* const made = new (storage) CodeCache(conf, &LookupBlock, shared);
        // What emitted code relies on, of this process: its own part in front has to look as the others'.
        const BlockOfCode& code = made->block_of_code;
        u64 check = 1;
        for (const u64 value : {mcl::bit_cast<u64>(code.GetCodeBegin()), mcl::bit_cast<u64>(code.GetReturnFromRunCodeAddress()),
                                mcl::bit_cast<u64>(code.GetForceReturnFromRunCodeAddress()), mcl::bit_cast<u64>(&LookupBlock),
                                mcl::bit_cast<u64>(made), mcl::bit_cast<u64>(conf.callbacks)}) {
            check = (check ^ value) * 0x100000001B3;
        }
        return shared->CheckPrelude(check) ? made : nullptr;
    }

    // None when the code is not of the kind that is shared, or there is no room for it.
    CodePtr GetSharedBlock(IR::LocationDescriptor location) {
        CodeCache* const common = CodeCaches::Get().shared.load();
        const auto is_shared = [&] { return SharedCode::Covers(A64::LocationDescriptor{location}.PC()); };
        if (!common || !is_shared()) {
            return nullptr;
        }
        if (const auto block = common->emitter.GetBasicBlock(location)) {
            return block->entrypoint;
        }
        std::vector<std::pair<u64, std::optional<u32>>> source;
        IR::Block ir_block = Translate(location, source);

        SharedCode& shared = *SharedCode::Get();
        const size_t shard = SharedCode::ShardOf(location.Value());
        std::unique_lock guard{common->lock};
        shared.Lock(shard);
        auto block = common->emitter.GetBasicBlock(location);
        if (!block && is_shared()) {
            u32 cold;
            if (const u32 start = shared.Begin(shard, cold)) {
                common->emitter.SetCold(cold);
                common->block_of_code.SetCodePtr(shared.Base() + start);
                block = common->emitter.Emit(ir_block);
            }
        }
        shared.Unlock(shard);
        common->emitter.LinkShared(common->emitter.TakeSharedLinks());
        return block ? block->entrypoint : nullptr;
    }

    // The code that calls this runs on to its next jump, so its cache has to stay for now.
    void LeaveFullCache() {
        left.push_back(cache);
        CodeCaches& caches = CodeCaches::Get();
        {
            std::unique_lock guard{caches.lock};
            if (caches.current == cache) {
                Replace(caches);
            }
        }
        UseCurrentCache();
    }

    CodePtr GetBlock(IR::LocationDescriptor location) {
        constexpr size_t MINIMUM_REMAINING_CODESIZE = 1 * 1024 * 1024;
        constexpr size_t COMMIT_STEP = 512 * 1024;
        if (const CodePtr entrypoint = GetSharedBlock(location)) {
            return entrypoint;
        }
        for (;;) {
            {
                std::shared_lock guard{cache->lock};
                if (const auto block = cache->emitter.GetBasicBlock(location)) {
                    return block->entrypoint;
                }
            }

            const u64 invalidations = cache->invalidations.load();
            std::vector<std::pair<u64, std::optional<u32>>> source;
            IR::Block ir_block = Translate(location, source);

            std::unique_lock guard{cache->lock};
            if (const auto block = cache->emitter.GetBasicBlock(location)) {
                return block->entrypoint;
            }
            if (invalidations != cache->invalidations.load()
                && std::any_of(source.begin(), source.end(), [this](const auto& word) { return conf.callbacks->MemoryReadCode(word.first) != word.second; })) {
                continue;
            }
            if (cache->block_of_code.SpaceRemaining() < MINIMUM_REMAINING_CODESIZE) {
                guard.unlock();
                LeaveFullCache();
                continue;
            }
            cache->block_of_code.EnsureMemoryCommitted(COMMIT_STEP);
            if (CodeSharing::own_block && CodeSharing::InRange(A64::LocationDescriptor{location}.PC())) {
                CodeSharing::own_block(location.Value());
            }
            return cache->emitter.Emit(ir_block).entrypoint;
        }
    }

    IR::Block Translate(IR::LocationDescriptor location, std::vector<std::pair<u64, std::optional<u32>>>& source) const {
        const auto get_code = [&](u64 vaddr) {
            source.emplace_back(vaddr, conf.callbacks->MemoryReadCode(vaddr));
            return source.back().second;
        };
        IR::Block ir_block = A64::Translate(A64::LocationDescriptor{location}, get_code,
                                            {conf.define_unpredictable_behaviour, conf.wall_clock_cntpct});
        Optimization::PolyfillPass(ir_block, cache->polyfill_options);
        Optimization::A64CallbackConfigPass(ir_block, conf);
        Optimization::NamingPass(ir_block);
        if (conf.HasOptimization(OptimizationFlag::GetSetElimination)) {
            Optimization::A64GetSetElimination(ir_block, conf.check_halt_on_memory_access);
            Optimization::DeadCodeElimination(ir_block);
        }
        if (conf.HasOptimization(OptimizationFlag::ConstProp)) {
            Optimization::ConstantPropagation(ir_block);
            Optimization::DeadCodeElimination(ir_block);
        }
        if (conf.HasOptimization(OptimizationFlag::MiscIROpt)) {
            Optimization::A64MergeInterpretBlocksPass(ir_block, conf.callbacks);
        }
        Optimization::IdentityRemovalPass(ir_block);
        if (conf.HasOptimization(OptimizationFlag::MiscIROpt) && cache->only_drops_tags) {
            Optimization::A64CleanAddresses(ir_block);
            Optimization::DeadCodeElimination(ir_block);
        }
        Optimization::VerificationPass(ir_block);
        return ir_block;
    }

    static inline thread_local Impl* executing;

    bool is_executing = false;

    const UserConfig conf;
    A64JitState jit_state;
    const std::unique_ptr<FastDispatchEntry[]> fast_dispatch_table;
    std::shared_ptr<CodeCache> cache;
    u64 generation = 0;
    std::vector<std::shared_ptr<CodeCache>> left;
};
Jit::Jit(UserConfig conf)
        : impl(std::make_unique<Jit::Impl>(conf)) {}

Jit::~Jit() = default;

HaltReason Jit::Run() {
    return impl->Run();
}

HaltReason Jit::Step() {
    return impl->Step();
}

bool Jit::InvalidateSharedCode(u64 start_address, size_t length) {
    return Impl::InvalidateSharedCode(start_address, length);
}

void Jit::AfterFork() {
    for (std::atomic<u64>& version : exclusive_versions) {
        version.store((version.load() + 1) & ~u64{1});
    }
}

bool Jit::TranslateWanted() {
    return impl->TranslateWanted();
}

void Jit::ForgetCode() {
    impl->ForgetCode();
}

u64 Jit::GetTPIDR() const {
    return impl->GetTPIDR();
}

void Jit::SetTPIDR(u64 value) {
    impl->SetTPIDR(value);
}

u64 Jit::GetTPIDRRO() const {
    return impl->GetTPIDRRO();
}

void Jit::SetTPIDRRO(u64 value) {
    impl->SetTPIDRRO(value);
}

void Jit::Reset() {
    impl->Reset();
}

void Jit::HaltExecution(HaltReason hr) {
    impl->HaltExecution(hr);
}

void Jit::ClearHalt(HaltReason hr) {
    impl->ClearHalt(hr);
}

u64 Jit::GetSP() const {
    return impl->GetSP();
}

void Jit::SetSP(u64 value) {
    impl->SetSP(value);
}

u64 Jit::GetPC() const {
    return impl->GetPC();
}

void Jit::SetPC(u64 value) {
    impl->SetPC(value);
}

u64 Jit::GetRegister(size_t index) const {
    return impl->GetRegister(index);
}

void Jit::SetRegister(size_t index, u64 value) {
    impl->SetRegister(index, value);
}

std::array<u64, 31> Jit::GetRegisters() const {
    return impl->GetRegisters();
}

void Jit::SetRegisters(const std::array<u64, 31>& value) {
    impl->SetRegisters(value);
}

Vector Jit::GetVector(size_t index) const {
    return impl->GetVector(index);
}

void Jit::SetVector(size_t index, Vector value) {
    impl->SetVector(index, value);
}

std::array<Vector, 32> Jit::GetVectors() const {
    return impl->GetVectors();
}

void Jit::SetVectors(const std::array<Vector, 32>& value) {
    impl->SetVectors(value);
}

u32 Jit::GetFpcr() const {
    return impl->GetFpcr();
}

void Jit::SetFpcr(u32 value) {
    impl->SetFpcr(value);
}

u32 Jit::GetFpsr() const {
    return impl->GetFpsr();
}

void Jit::SetFpsr(u32 value) {
    impl->SetFpsr(value);
}

u32 Jit::GetPstate() const {
    return impl->GetPstate();
}

void Jit::SetPstate(u32 value) {
    impl->SetPstate(value);
}

void Jit::ClearExclusiveState() {
    impl->ClearExclusiveState();
}

bool Jit::IsExecuting() const {
    return impl->IsExecuting();
}

}  // namespace Dynarmic::A64
