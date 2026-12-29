// SPDX-License-Identifier: GPL-3.0-or-later

// The memory of surfaces: Windows sections that the session's first process keeps, one for each
// surface or one that the graphics device uses in place, for many.
#pragma once
#include <cstdint>

namespace idroid::surface_memory {

struct Memory {
  uint64_t section;  // in the first process; 0: none
  uint64_t object;   // see guest_space::Object
  uint64_t offset;   // in the device's section
};
bool make(uint64_t size, Memory* out);
// A part of the device's section.
Memory in_ram(uint64_t section, uint64_t offset);
void drop(const Memory& memory);  // existing mappings stay
// In the guest's address space, to be given back with vm::deallocate(). 0 on failure.
uint64_t map(const Memory& memory, uint64_t size);
// The start of it, outside the guest's address space. Null on failure.
void* map_in_host(const Memory& memory, uint64_t size);
void unmap_in_host(void* address);
bool clear(const Memory& memory, uint64_t size);

bool process_runs(uint32_t host_pid);
uint32_t this_process();

}  // namespace idroid::surface_memory
