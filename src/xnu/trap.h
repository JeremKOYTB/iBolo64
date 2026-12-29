// SPDX-License-Identifier: GPL-3.0-or-later

// What iDroid's modules know of the system call layer (its kernel/trap.h).
#pragma once
#include <cstddef>
#include <cstdint>

namespace idw {
class GuestCpu;
}
namespace idroid {
struct ThreadHost;
}

namespace idroid::trap {

struct Ctx {
  idw::GuestCpu* cpu;
  ThreadHost* th;
};

// The answer of a BSD call: a Darwin errno, or up to two values.
struct Sys {
  int error = 0;
  uint64_t value = 0, second = 0;
  static Sys ok(uint64_t value = 0, uint64_t second = 0) { return {0, value, second}; }
  static Sys fail(int error) { return {error, 0, 0}; }
};

bool copy_in(void* to, uint64_t from, size_t size);
bool copy_out(uint64_t to, const void* from, size_t size);

// Runs Mach trap `number` (positive) and returns what goes into x0.
uint64_t mach(Ctx& c, int number, const uint64_t* a);

// proc_taskinfo of a process: sizes, then user and system time in ns.
void task_counters(int host_pid, uint8_t (&task)[96], bool want_vsize = true);

struct AuditIdentity { int32_t asid, auid; };
int32_t audit_auid_of(int32_t asid);
AuditIdentity audit_identity_of_pid(int32_t pid);

// Whether the program is signed with entitlement `key`; its value as text in `out`.
bool entitlement(const char* guest_path, const char* key, char* out, size_t size);

// Whether this process may act as `persona` when a message's voucher carries it.
bool persona_adoptable(uint32_t persona);

const char* bsd_name(int number);
const char* mach_name(int number);

}  // namespace idroid::trap

// A checked write to guest memory: 0, or -1 where it is not writable.
inline int idroid_guest_write(void* to, const void* from, size_t size) {
  return idroid::trap::copy_out(reinterpret_cast<uint64_t>(to), from, size) ? 0 : -1;
}
