// SPDX-License-Identifier: GPL-3.0-or-later

// Guest processes as Windows processes. fork() clones this process with its memory
// copy-on-write, as the guest expects: every address stays the same in the child.
#pragma once
#include <cstdint>

#include "wrappers/guest_cpu.h"

namespace idw::ikernel {

struct ForkResult {
  int error = 0;  // Darwin errno
  bool child = false;
  uint32_t pid = 0;  // the child's, in the parent
};

// cpu is the calling guest thread's, the only one the child has.
ForkResult fork_process(GuestCpu& cpu);

// wait4() without rusage. Returns 0 or a Darwin errno; *pid is 0 when WNOHANG found nothing.
int wait_process(int32_t which, uint32_t options, uint32_t* pid, int32_t* status);

// Remembers a child that posix_spawn() has started, with a handle to its Windows process.
void add_child(int32_t pid, uint32_t host_pid, void* process);

void yield_processor();

// Ends the process at once. A cloned process has no Win32 session to shut down.
[[noreturn]] void end_process(int code);
[[noreturn]] void end_by_signal(int signal);

}  // namespace idw::ikernel
