// SPDX-License-Identifier: GPL-3.0-or-later

// What the MIG routines ask of the host.
#pragma once
#include <cstddef>
#include <cstdint>

#include "memobj.h"

namespace idroid::mig {

inline constexpr int PROT_NONE = 0, PROT_READ = 1, PROT_WRITE = 2, PROT_EXEC = 4;

int ncpu();
uint64_t memsize();
// Four counters of 10 ms each per processor: user, system, idle, nice.
void processor_load(uint32_t* ticks, int count);
// host_pid <= 0: this process.
void read_task_mem(int32_t host_pid, uint64_t* virtual_size, uint64_t* resident, uint64_t* resident_peak);
// HOST_VM_INFO64 in guest pages. Returns how many words were written.
uint32_t vm_stats(int32_t* out, uint32_t cap, bool* have_occupancy = nullptr);

struct CpuTime { int64_t tv_sec, tv_usec; };
struct rusage { CpuTime ru_utime, ru_stime; };
inline constexpr int RUSAGE_SELF = 0;
void getrusage(int, rusage* out);

// Guest pages of [lo, hi) that are in memory, looking at no more than `limit` bytes.
uint32_t resident_pages(uint64_t lo, uint64_t hi, uint64_t limit);
// Another process's memory, by its Windows process id.
bool region_of_process(int32_t host_pid, uint64_t at, memobj::Region* out);
bool read_process(int32_t host_pid, uint64_t from, void* to, size_t size);

}  // namespace idroid::mig
