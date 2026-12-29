// SPDX-License-Identifier: GPL-3.0-or-later

// System call dispatch. The JIT calls trap() for every guest `svc`.
//
// x16 selects the call, as XNU's handle_svc does:
//   0x80000000      platform call (x3 = code: 2 set cthread, 3 get cthread)
//   negative        Mach trap -x16; result (kern_return_t) in x0
//   0               indirect BSD syscall, number in x0, arguments from x1
//   positive        BSD syscall; on error PSTATE.C is set and x0 = errno
#pragma once
#include <cstdint>

#include "wrappers/guest_cpu.h"

namespace idw::ikernel {

struct Process {
  bool log = false;
  bool gpu = true;       // draw with the graphics device
  uint64_t memory = 6ull << 30;  // that iOS believes to have: it sizes its caches by this
  unsigned refresh = 60;  // pictures a second at most
  char serial[33] = {};  // that iOS shows; empty: the one of the registry
  bool log_missing = false;  // what iOS asks for and is not here
  bool gpu_log = false;  // and print what it does
  wchar_t record[260] = {};  // the directory for wrappers/block_recorder.h
  char log_of[128] = {};  // programs to log anyway: names with commas between
  char messages_of[128] = {};  // programs whose messages to iOS's log to print
};

// GuestCpu::SvcHandler; context is the Process.
void trap(GuestCpu& cpu, uint32_t imm, void* context);

}  // namespace idw::ikernel
