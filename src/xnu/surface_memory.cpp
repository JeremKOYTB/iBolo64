// SPDX-License-Identifier: GPL-3.0-or-later

#include "surface_memory.h"

#include <windows.h>

#include <cstring>

#include "memobj.h"
#include "vm.h"

namespace idroid::surface_memory {
namespace {

namespace space = idw::guest_space;

constexpr uint64_t kRamObject = 1ull << 63 | 2, kGranularity = 0x10000;

// A handle of this process, to be closed.
HANDLE open(const Memory& memory) {
  const HANDLE keeper = memobj::open_keeper();
  HANDLE section = nullptr;
  if (!keeper) return nullptr;
  if (!DuplicateHandle(keeper, reinterpret_cast<HANDLE>(memory.section), GetCurrentProcess(), &section, 0, FALSE,
                       DUPLICATE_SAME_ACCESS))
    section = nullptr;
  CloseHandle(keeper);
  return section;
}

}  // namespace

bool make(uint64_t size, Memory* out) {
  space::Object object;
  if (!space::create_object(size, &object)) return false;
  const HANDLE keeper = memobj::open_keeper();
  HANDLE kept = nullptr;
  const bool ok = keeper && DuplicateHandle(GetCurrentProcess(), object.section, keeper, &kept, 0, FALSE,
                                            DUPLICATE_SAME_ACCESS);
  if (keeper) CloseHandle(keeper);
  CloseHandle(object.section);
  if (ok) *out = {reinterpret_cast<uint64_t>(kept), object.id, 0};
  return ok;
}

Memory in_ram(uint64_t section, uint64_t offset) { return {section, kRamObject, offset}; }

void drop(const Memory& memory) {
  if (memory.object == kRamObject) return;
  const HANDLE keeper = memory.section ? memobj::open_keeper() : nullptr;
  if (!keeper) return;
  DuplicateHandle(keeper, reinterpret_cast<HANDLE>(memory.section), nullptr, nullptr, 0, FALSE, DUPLICATE_CLOSE_SOURCE);
  CloseHandle(keeper);
}

uint64_t map(const Memory& memory, uint64_t size) {
  constexpr uint32_t kAnywhere = 1;
  const HANDLE section = open(memory);
  uint64_t address = 0;
  if (!section) return 0;
  if (vm::map_anon(&address, size, 0, kAnywhere, 0)) address = 0;
  if (address && !space::map_object(address, size, space::kRead | space::kWrite, {section, memory.offset, memory.offset + size, memory.object}, false)) {
    vm::deallocate(address, size);
    address = 0;
  }
  CloseHandle(section);
  return address;
}

void* map_in_host(const Memory& memory, uint64_t size) {
  const HANDLE section = open(memory);
  if (!section) return nullptr;
  const uint64_t start = memory.offset & ~(kGranularity - 1), before = memory.offset - start;
  void* const view = MapViewOfFile(section, FILE_MAP_WRITE, static_cast<DWORD>(start >> 32), static_cast<DWORD>(start), before + size);
  CloseHandle(section);
  return view ? static_cast<uint8_t*>(view) + before : nullptr;
}
void unmap_in_host(void* address) {
  UnmapViewOfFile(reinterpret_cast<void*>(reinterpret_cast<uintptr_t>(address) & ~(kGranularity - 1)));
}
bool clear(const Memory& memory, uint64_t size) {
  void* const at = map_in_host(memory, size);
  if (!at) return false;
  memset(at, 0, size);
  unmap_in_host(at);
  return true;
}

bool process_runs(uint32_t host_pid) {
  const HANDLE process = OpenProcess(SYNCHRONIZE, FALSE, host_pid);
  const bool runs = process && WaitForSingleObject(process, 0) == WAIT_TIMEOUT;
  if (process) CloseHandle(process);
  return runs;
}
uint32_t this_process() { return GetCurrentProcessId(); }

}  // namespace idroid::surface_memory
