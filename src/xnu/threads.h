// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once
#include <cstdint>

#include "kernel/qos_nice.h"
#include "trap.h"

namespace idroid::threads {

// From bsdthread_register.
struct Registration {
  uint64_t thread_start, wqthread, pthread_size;
  uint32_t tsd_offset;
  uint32_t mach_thread_self_offset;  // the slot that holds the thread's port
};
extern Registration g_reg;

// arm_thread_state64: x0..x28, fp, lr, sp, pc, cpsr, flags.
struct GuestState {
  uint64_t x[29];
  uint64_t fp, lr, sp, pc;
  uint32_t cpsr, flags;
};
static_assert(sizeof(GuestState) == 68 * 4);

// thread_create_running: starts a thread of no pthread. Returns 0 or an errno.
int spawn_state(const GuestState& state, uint32_t thread_port);

// A policy for the thread of this port. Of the priorities only the real-time one is applied.
bool qos_nice_apply_policy(uint32_t port, qos_nice::PolicyAction action);

// ---- the workqueue ----

trap::Sys workq_kernreturn(trap::Ctx& c, const uint64_t* a);
// The workqueue's kqueue, or a workloop, has events: a worker will collect them.
void kevent_request(bool manager);
void workloop_request(uint64_t id, int32_t qos);
// The calling thread ends, or is the only one left in a cloned process.
void worker_exit();
void reset_after_fork();

// Around a wait: a worker that sleeps lets another one run.
struct BlockingGuard {
  BlockingGuard();
  ~BlockingGuard();
  BlockingGuard(const BlockingGuard&) = delete;
  bool active;
};

}  // namespace idroid::threads
