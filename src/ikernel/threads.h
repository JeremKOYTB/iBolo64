// SPDX-License-Identifier: GPL-3.0-or-later

// Guest threads. Each is a host thread with a JIT of its own, so they run in parallel.
// The register and flag conventions follow iDroid's kernel/threads.cpp (GPL-3.0-or-later).
#pragma once
#include <cstdint>

#include "ikernel/trap.h"
#include "wrappers/guest_cpu.h"

namespace idw::ikernel::threads {

// Called once, before any other thread starts.
void init(Process& process);

// Starts a host thread that runs guest code. `prepare` runs on it first: it registers the thread
// and sets the registers.
bool start(void (*prepare)(GuestCpu& cpu, void* argument), void* argument);

// These return 0 or a Darwin errno.
int register_process(const uint64_t* a, uint64_t* features);
int create(const uint64_t* a, uint64_t* pthread);
// Ends the calling guest thread; returns only to unwind it.
void terminate(GuestCpu& cpu, const uint64_t* a);

// Runs guest code on the calling host thread until the guest thread ends. A guest fault
// ends the process.
void run(GuestCpu& cpu);

}  // namespace idw::ikernel::threads
