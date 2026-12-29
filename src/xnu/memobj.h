// SPDX-License-Identifier: GPL-3.0-or-later

// Mach memory entries and remapping, with iDroid's names (kernel/memobj.h).
#pragma once
#include <cstdint>

namespace idroid::memobj {

// The port's data of an entry: its index, and above it the protections it does not give.
inline uint64_t entry_index(uint64_t data) { return data & 0xFFFFFFFFu; }
inline int entry_prot(uint64_t data) { return 7 & ~static_cast<int>(data >> 32); }

// Called once, in the first process, after shm::init().
void init();

// The session's first process, for DuplicateHandle(): it keeps handles for all. To be closed.
void* open_keeper();

enum class Ledger : uint8_t { kNone, kTagged, kPurgeable };
Ledger ledger_of(uint64_t index);

int make_entry(uint64_t* size, uint64_t offset, uint32_t permission, uint32_t parent, uint32_t* name);
void port_gone(uint64_t index);

inline constexpr int kExactProt = 0x100;
int map_entry(uint64_t index, uint64_t* address, uint64_t size, uint64_t mask, uint32_t flags, uint64_t offset,
              bool copy, int prot);
int map_entry_remote(int task, uint64_t index, uint64_t* address, uint64_t size, uint64_t mask, uint32_t flags,
                     uint64_t offset, bool copy, int prot);
int remap(uint64_t* address, uint64_t size, uint64_t mask, uint32_t flags, uint64_t from, bool copy, int* prot,
          int* max, bool prot_given = false);
int remap_remote(int task, uint64_t* address, uint64_t size, uint64_t mask, uint32_t flags, uint64_t from,
                 bool copy, int* prot, int* max, bool prot_given = false);
int vm_copy(uint64_t from, uint64_t size, uint64_t to);

struct Region {
  uint64_t lo, hi, offset;
  int prot;
  bool shared;
};
// The first mapped region that ends above `at`.
bool region(uint64_t at, Region* out);

inline void note_region(uint64_t, uint64_t) {}
inline void task_gone(int) {}

}  // namespace idroid::memobj
