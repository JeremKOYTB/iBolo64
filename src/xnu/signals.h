// SPDX-License-Identifier: GPL-3.0-or-later

// What the kernel keeps of each guest thread, signals, and Mach's operations on threads. The names
// are those of iDroid's kernel/signals.h.
//
// Signals are delivered on the way back into guest code (before_guest), where the thread's
// registers are in order. Whoever has work for a thread there interrupts it.
#pragma once
#include <atomic>
#include <cstdint>

#include "trap.h"
#include "wrappers/guest_cpu.h"

namespace idroid {

struct ThreadHost {
  idw::GuestCpu* cpu;  // none before the thread runs
  uint32_t thread_port, reply_port;  // names in this process's space
  uint64_t thread_port_key;
  uint32_t guest_tid;
  bool realtime;
  std::atomic<uint32_t> suspend_count;
  int32_t terminating;
  bool pthread_made;
  std::atomic<uint32_t>* location_wait;  // what a Mach send blocks on

  uint32_t place;                 // for futex::interrupt
  std::atomic<uint32_t> outside;  // not in guest code: its registers can be read
  uint32_t signal_mask;
  std::atomic<uint32_t> pending;  // sent to this thread alone
  uint64_t alt_stack, alt_stack_size;  // size 0: none
  bool on_alt_stack;
  // sigsuspend(): the mask to go back to once a signal has been handled.
  bool has_saved_mask;
  uint32_t saved_mask;
  // A call that ended with EINTR and starts again when the handler allows it.
  bool can_restart;
  uint64_t restart_x0;
};

// Registers the calling host thread as one that runs guest code with `cpu`, under a port of
// its own unless `port` names one already.
ThreadHost* thread_prepare(idw::GuestCpu& cpu, uint32_t port = 0);
// The same in two steps, so that a new thread can be found before it runs. The second is for the
// thread itself.
ThreadHost* thread_announce(uint32_t port, uint32_t signal_mask, bool suspended);
void thread_adopt(ThreadHost* th, idw::GuestCpu& cpu);
void thread_forget(ThreadHost* th);  // it could not be started
// The thread is done: its port dies.
void thread_retire();
// In a cloned process, once it has its own port space: this thread is the only one.
void threads_after_fork_child();
ThreadHost* self_thread();
inline ThreadHost* current_thread() { return self_thread(); }

struct LiveThread {
  uint32_t port;
  uint64_t key;
};
uint32_t live_threads(LiveThread* out, uint32_t max);

inline bool thread_ending() {
  const ThreadHost* th = self_thread();
  return th && __atomic_load_n(&th->terminating, __ATOMIC_ACQUIRE);
}

// Called once, in the first process.
void signals_init();
// Every process has a thread that finds a thread for each signal and handles the fatal ones.
void start_signal_thread();
// A new program keeps the signals its process ignores and the calling thread's mask; the rest goes
// back to the defaults.
uint32_t signals_ignored();
void signals_adopt(uint32_t ignored, uint32_t mask);
// A program is about to be replaced: the ports of its threads die.
void threads_before_exec();
bool guest_signal_has_pending(ThreadHost* th);  // one it would handle now
bool needs_attention(ThreadHost* th);           // before_guest() has something to do
bool signal_call(ThreadHost* th, int number, const uint64_t* a, trap::Sys* out);
// sigreturn(context, style). True: the registers are those of the context now.
bool signal_return(ThreadHost* th, const uint64_t* a);
// Enters the program's handler for a fault of the guest. False when it has none.
bool deliver_fault(ThreadHost* th, const idw::GuestFault& fault);
int fault_signal(const idw::GuestFault& fault, int* code);

// Signals no thread can block, and what a worker of the workqueue lets through.
inline constexpr uint32_t kUnblockable = 1u << 8 | 1u << 16;
inline constexpr uint32_t kWorkerMask = ~(kUnblockable | 0xFF8u | 1u << 12);

// Mach operations on a thread of this process, by its port's name. kern_return_t results.
int thread_suspend_port(uint32_t port);
int thread_resume_port(uint32_t port);
int thread_terminate_port(uint32_t port);
int thread_get_state_port(uint32_t port, uint32_t flavor, uint32_t* out, uint32_t* count);
int thread_info_port(uint32_t port, int32_t flavor, uint32_t* out, uint32_t* count);

// Starts a thread of the kernel's own. It ends with the process.
bool start_kernel_thread(void* (*main)(void*), void* argument = nullptr);

}  // namespace idroid
