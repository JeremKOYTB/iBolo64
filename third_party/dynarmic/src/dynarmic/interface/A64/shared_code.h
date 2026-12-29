/* This file is part of the dynarmic project.
 * SPDX-License-Identifier: 0BSD
 */

#pragma once

#include <cstddef>
#include <cstdint>

/// Emitted code that several processes share. It is for guest code that has the same bytes at the
/// same address in each of them. The processes have to run the same program image at the same
/// address, and their UserConfigs have to be equal.
namespace Dynarmic::A64::CodeSharing {

constexpr size_t lock_count = 16;
constexpr size_t name_size = 260;

struct Locks {
    void (*lock)(size_t index);  // may outlive a holder that dies
    void (*unlock)(size_t index);
};

/// Makes the memory and gives its section, inheritable, or maps the one that `*section` names.
/// Before the first Jit. Without it, or when it fails, every process emits its own code.
///
/// With `file`, an open file (readable, writable, executable), the memory is that file and the code
/// is there again for the next session with the same `key`, which has to stand for everything the
/// code depends on: the program image and its address, the processor, the guest code. A file with
/// another key, or that a crash of the system may have left half written, starts empty. But when only
/// the program image or the processor is another one, and `guest`, which stands for the guest code,
/// is the same, the places stay and it is remembered which blocks there were: see WantedCount.
///
/// `first`: locations of blocks that are translated before the others when the file starts empty,
/// in this order. What runs together is then together in memory, and the processor does not wait for it.
bool Init(void** section, Locks locks, void* file = nullptr, std::uint64_t key = 0, std::uint64_t guest = 0,
          const std::uint64_t* first = nullptr, std::size_t first_count = 0);

/// Called with the location of each block that a process emits for itself, though it is in a range of
/// AddRange: after Jit::InvalidateSharedCode of everything, that is what runs, in order. Or null.
extern void (*own_block)(std::uint64_t location);

/// Whether the code at this guest address is in a range.
bool InRange(std::uint64_t pc);

/// How many blocks of an earlier session Jit::TranslateWanted() has yet to translate again.
std::size_t WantedCount();

/// The first process, when no other uses the memory any more: the file is complete.
void Close();

/// Guest code of this range is the same in every process that calls this with it. Code of a group
/// may jump directly to other code of the group only; when a part of it changes, a process stops
/// using what is shared of the whole group.
void AddRange(std::uint64_t start, std::uint64_t size, unsigned group = 0);

/// A place in [low, high) that is only for the image with this identity, now and in the sessions
/// after this one; 0 when there is none left. The identity has to stand for all of its code.
/// ImageAt() gives the name (empty when it is too long) and the kind back.
std::uint64_t PlaceOf(const std::uint64_t (&identity)[2], std::uint64_t size, std::uint64_t low, std::uint64_t high,
                      const char16_t* name = u"", std::uint32_t kind = 0);

/// The images that have a place, by index; false after the last one.
bool ImageAt(std::size_t index, const char16_t** name, std::uint32_t* kind);

}  // namespace Dynarmic::A64::CodeSharing