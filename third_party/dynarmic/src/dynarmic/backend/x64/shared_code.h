/* This file is part of the dynarmic project.
 * SPDX-License-Identifier: 0BSD
 */

#pragma once

#include <atomic>
#include <cstddef>
#include <vector>

#include <mcl/stdint.hpp>

#include "dynarmic/interface/A64/shared_code.h"

namespace Dynarmic::Backend::X64 {

/// The code buffer that all processes map at one address, with its records. Offsets are from the
/// start of the buffer, which begins with the process's own prelude. Code, once here, stays.
///
/// It is in shards, by guest page, with a lock each. A process may be killed at any moment, also
/// while it holds a lock: after every single store the records are good for the others.
class SharedCode final {
public:
    static constexpr size_t shard_count = A64::CodeSharing::lock_count;
    static constexpr size_t prelude_size = 16 * 1024 * 1024;
    static constexpr size_t shard_size = 116 * 1024 * 1024;  // all within reach of a jump
    static constexpr size_t total_size = prelude_size + shard_count * shard_size;

    /// A memory access that may fault.
    struct Access {
        u64 pc;  // of the guest
        u32 rip, resume, callback;
        u32 address;  // for the callback, if not 0: the lowest bit is set, then the register, then its offset (24 bits)
    };
    /// A displacement of emitted code that is to lead to the block at `target`.
    struct Link {
        u64 target;
        u32 displacement;
    };

    /// The one of this process, or none.
    static SharedCode* Get();
    /// The next of the blocks that WantedCount() counts, each for one caller. How many; 0 at the end.
    static size_t TakeWanted(u64* locations, size_t room);
    /// Whether the code at this guest address is shared.
    static bool Covers(u64 pc);
    /// This process has changed guest code of the range: it no longer uses what is shared.
    /// False when nothing of it was.
    static bool Leave(u64 first, u64 last);

    u8* Base() const;
    /// Whether this process's prelude is as the others'.
    bool CheckPrelude(u64 check);

    static size_t ShardOf(u64 location);
    void Lock(size_t shard);
    void Unlock(size_t shard);

    /// Where the block is, or 0.
    u32 Find(u64 location) const;

    /// With the shard's lock held: where the next block of it goes, or 0 when it is full. What of the
    /// block hardly ever runs goes elsewhere, so that the rest is close together: down from `cold`.
    u32 Begin(size_t shard, u32& cold);
    /// With the lock held: the block is complete. Gives the first of the links that waited for it.
    u32 Finish(u64 location, u32 entrypoint, u32 end, u32 cold, std::vector<Access>& accesses);
    /// Goes through the links that waited for a block of the shard.
    u32 NextLink(size_t shard, u32& at) const;
    /// With the lock of the target's shard held: false when the target is there already, or its
    /// shard is full.
    bool AddLink(const Link& link);

    const Access* FindAccess(u32 rip) const;

    /// Where the constant is; it stays there.
    void* Constant(u64 lower, u64 upper);
};

}  // namespace Dynarmic::Backend::X64