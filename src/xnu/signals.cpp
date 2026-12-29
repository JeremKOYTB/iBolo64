// SPDX-License-Identifier: GPL-3.0-or-later

#include "signals.h"

#include <process.h>
#include <windows.h>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstring>
#include <memory>
#include <utility>
#include <vector>

#include "base/world.h"
#include "commpage.h"
#include "darwin.h"
#include "ikernel/crash_report.h"
#include "ikernel/futex.h"
#include "ikernel/process.h"
#include "kernel/gen/trap_names.inc"
#include "kernel/ipc.h"
#include "log.h"
#include "proc.h"
#include "shm.h"
#include "threads.h"
#include "vm/guest_space.h"

namespace idroid {
namespace {

namespace futex = idw::ikernel::futex;

constexpr int kSuccess = 0, kInvalidArgument = 4, kFailure = 5, kTerminated = 37, kDenied = 53;
constexpr unsigned kHostStack = 256 * 1024;

SRWLOCK g_lock = SRWLOCK_INIT;
std::vector<ThreadHost*> g_threads;
thread_local ThreadHost* t_self = nullptr;
// setitimer(ITIMER_REAL), in ticks of the counter; the signal thread keeps it.
std::atomic<uint64_t> g_timer_at, g_timer_interval;

struct Guard {
  Guard() { AcquireSRWLockExclusive(&g_lock); }
  ~Guard() { ReleaseSRWLockExclusive(&g_lock); }
};

// With the lock held.
ThreadHost* find(uint32_t port) {
  const uint64_t key = ipc::kobject_key(port, mig::Kobj::kThread);
  for (ThreadHost* th : g_threads)
    if (th->thread_port == port || (key && th->thread_port_key == key)) return th;
  return nullptr;
}

}  // namespace

ThreadHost* self_thread() { return t_self; }

ThreadHost* thread_announce(uint32_t port, uint32_t signal_mask, bool suspended) {
  auto th = std::make_unique<ThreadHost>();
  th->pthread_made = port != 0;
  th->thread_port = port ? port : ipc::kobject_port(mig::Kobj::kThread, 0);
  th->thread_port_key = ipc::kobject_key(th->thread_port, mig::Kobj::kThread);
  th->signal_mask = signal_mask;
  th->suspend_count = suspended;
  th->outside = 1;
  Guard guard;
  g_threads.push_back(th.get());
  return th.release();
}
void thread_adopt(ThreadHost* th, idw::GuestCpu& cpu) {
  t_self = th;
  Guard guard;
  th->guest_tid = GetCurrentThreadId();
  th->place = futex::place();
  th->cpu = &cpu;
  if (th->realtime) SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_TIME_CRITICAL);
}
void thread_forget(ThreadHost* th) {
  {
    Guard guard;
    std::erase(g_threads, th);
  }
  delete th;
}
ThreadHost* thread_prepare(idw::GuestCpu& cpu, uint32_t port) {
  ThreadHost* const th = thread_announce(port, port ? kWorkerMask : 0, false);
  thread_adopt(th, cpu);
  return th;
}
void thread_retire() {
  ThreadHost* const th = std::exchange(t_self, nullptr);
  if (!th) return;
  {
    Guard guard;
    std::erase(g_threads, th);
  }
  ipc::kobject_destroy_key(th->thread_port_key);
  delete th;
}

void threads_after_fork_child() {
  ThreadHost* const th = t_self;
  for (ThreadHost* other : g_threads)
    if (other != th) delete other;
  g_threads.assign(1, th);
  th->guest_tid = GetCurrentThreadId();
  th->suspend_count = 0;
  th->pending = 0;
  th->place = futex::place();
  g_timer_at = 0;
  th->reply_port = 0;
  th->thread_port = ipc::kobject_port(mig::Kobj::kThread, 0);
  th->thread_port_key = ipc::kobject_key(th->thread_port, mig::Kobj::kThread);
}

void threads_before_exec() {
  Guard guard;
  for (const ThreadHost* th : g_threads) ipc::kobject_destroy_key(th->thread_port_key);
}

uint32_t live_threads(LiveThread* out, uint32_t max) {
  Guard guard;
  uint32_t n = 0;
  for (const ThreadHost* th : g_threads)
    if (n < max && th->thread_port_key) out[n++] = {th->thread_port, th->thread_port_key};
  return n;
}

namespace {

void interrupt(ThreadHost& th) {
  if (!th.cpu) return;  // it looks before it runs
  th.cpu->interrupt();
  futex::interrupt(th.place);
}

// Runs `use` once the registers of a suspended thread hold still.
template <typename F>
int with_stopped(uint32_t port, F use) {
  for (;;) {
    {
      Guard guard;
      ThreadHost* const th = find(port);
      if (!th || th->terminating) return kInvalidArgument;
      if (th == t_self || (th->suspend_count.load() && th->outside.load())) return use(*th);
      if (!th->suspend_count.load()) return kFailure;
      interrupt(*th);
    }
    idw::world::Blocking blocking;
    Sleep(0);
  }
}

}  // namespace

int thread_suspend_port(uint32_t port) {
  {
    Guard guard;
    ThreadHost* const th = find(port);
    if (!th) return kInvalidArgument;
    if (th->terminating) return kTerminated;
    th->suspend_count.fetch_add(1);
    if (th == t_self) return kSuccess;  // stops on its way back
    interrupt(*th);
  }
  return with_stopped(port, [](ThreadHost&) { return kSuccess; });
}
int thread_resume_port(uint32_t port) {
  Guard guard;
  ThreadHost* const th = find(port);
  if (!th) return kInvalidArgument;
  if (!th->suspend_count.load()) return kFailure;
  if (th->suspend_count.fetch_sub(1) == 1) futex::wake_word(&th->suspend_count, UINT32_MAX);
  return kSuccess;
}
int thread_terminate_port(uint32_t port) {
  Guard guard;
  ThreadHost* th = find(port);
  if (!th) return kInvalidArgument;
  if (th->pthread_made) return kDenied;
  if (th->terminating) return kTerminated;
  __atomic_store_n(&th->terminating, 1, __ATOMIC_RELEASE);
  futex::wake_word(&th->suspend_count, UINT32_MAX);
  interrupt(*th);
  return kSuccess;
}

int thread_get_state_port(uint32_t port, uint32_t flavor, uint32_t* out, uint32_t* count) {
  constexpr uint32_t kWords = sizeof(threads::GuestState) / 4;
  const uint32_t head = flavor == 1 ? 2 : 0;
  if ((flavor != 1 && flavor != 6) || *count < head + kWords) return kInvalidArgument;
  threads::GuestState state{};
  const int result = with_stopped(port, [&](ThreadHost& th) {
    if (!th.cpu) return kFailure;
    for (unsigned i = 0; i < 29; ++i) state.x[i] = th.cpu->x(i);
    state.fp = th.cpu->x(29);
    state.lr = th.cpu->x(30);
    state.sp = th.cpu->sp();
    state.pc = th.cpu->pc();
    state.cpsr = th.cpu->pstate();
    return kSuccess;
  });
  if (result) return result;
  if (head) {
    out[0] = 6;
    out[1] = kWords;
  }
  memcpy(out + head, &state, sizeof state);
  *count = head + kWords;
  return kSuccess;
}
bool threads::qos_nice_apply_policy(uint32_t port, qos_nice::PolicyAction action) {
  using Op = qos_nice::PolicyOp;
  if (action.op != Op::kSetRealtime && action.op != Op::kResetStandard && action.op != Op::kSetFixed) return true;
  Guard guard;
  ThreadHost* const th = find(port);
  if (!th) return false;
  const bool realtime = action.op == Op::kSetRealtime;
  if (std::exchange(th->realtime, realtime) == realtime || !th->cpu) return true;  // thread_adopt() does it
  const HANDLE handle = OpenThread(THREAD_SET_LIMITED_INFORMATION, FALSE, th->guest_tid);
  if (!handle) return false;
  const bool done = SetThreadPriority(handle, realtime ? THREAD_PRIORITY_TIME_CRITICAL : THREAD_PRIORITY_NORMAL);
  CloseHandle(handle);
  return done;
}
int thread_info_port(uint32_t port, int32_t flavor, uint32_t* out, uint32_t* count) {
  Guard guard;
  const ThreadHost* th = find(port);
  if (!th) return kInvalidArgument;
  uint64_t user = 0, system = 0;  // in 100 ns
  if (const HANDLE handle = OpenThread(THREAD_QUERY_LIMITED_INFORMATION, FALSE, th->guest_tid)) {
    FILETIME created, exited, kernel_time, user_time;
    if (GetThreadTimes(handle, &created, &exited, &kernel_time, &user_time)) {
      user = static_cast<uint64_t>(user_time.dwHighDateTime) << 32 | user_time.dwLowDateTime;
      system = static_cast<uint64_t>(kernel_time.dwHighDateTime) << 32 | kernel_time.dwLowDateTime;
    }
    CloseHandle(handle);
  }
  const uint32_t suspended = th->suspend_count.load();
  const uint32_t state = suspended ? 2 : 1;  // TH_STATE_STOPPED, TH_STATE_RUNNING
  uint32_t v[28] = {};
  uint32_t words;
  switch (flavor) {
    case 3: {  // THREAD_BASIC_INFO
      words = 10;
      const uint32_t info[10] = {static_cast<uint32_t>(user / 10000000), static_cast<uint32_t>(user / 10 % 1000000),
                                 static_cast<uint32_t>(system / 10000000), static_cast<uint32_t>(system / 10 % 1000000),
                                 0, 1 /*POLICY_TIMESHARE*/, state, 0, suspended, 0};
      memcpy(v, info, sizeof info);
      break;
    }
    case 4: {  // THREAD_IDENTIFIER_INFO: thread_id, thread_handle, dispatch_qaddr
      words = 6;
      const uint64_t info[3] = {th->guest_tid, th->cpu ? th->cpu->thread_pointer() : 0, 0};
      memcpy(v, info, sizeof info);
      break;
    }
    case 5: {  // THREAD_EXTENDED_INFO
      words = 28;
      const uint64_t times[2] = {user * 100, system * 100};
      memcpy(v, times, sizeof times);
      const uint32_t rest[8] = {0, 1, state, 0, 0, 31, 31, 63};
      memcpy(v + 4, rest, sizeof rest);
      break;
    }
    case 10: {  // THREAD_SCHED_TIMESHARE_INFO
      words = 5;
      const uint32_t info[5] = {63, 31, 31, 0, 0};
      memcpy(v, info, sizeof info);
      break;
    }
    default: return kInvalidArgument;
  }
  if (*count < words) return kInvalidArgument;
  memcpy(out, v, words * 4);
  *count = words;
  return kSuccess;
}

bool start_kernel_thread(void* (*main)(void*), void* argument) {
  struct Start {
    void* (*main)(void*);
    void* argument;
  };
  Start* const start = new Start{main, argument};
  idw::world::thread_starting();
  const uintptr_t handle = _beginthreadex(
      nullptr, kHostStack,
      [](void* argument) -> unsigned {
        const Start start = *static_cast<Start*>(argument);
        delete static_cast<Start*>(argument);
        start.main(start.argument);
        idw::world::thread_exiting();
        return 0;
      },
      start, STACK_SIZE_PARAM_IS_A_RESERVATION, nullptr);
  if (!handle) {
    idw::world::thread_not_started();
    delete start;
    return false;
  }
  CloseHandle(reinterpret_cast<HANDLE>(handle));
  return true;
}

// ---- signals ----

namespace {

namespace d = darwin;
using trap::Sys;

constexpr uint32_t bit(int signal) { return 1u << (signal - 1); }
enum : int { kSigill = 4, kSigtrap = 5, kSigkill = 9, kSigbus = 10, kSigsegv = 11, kSigalrm = 14, kSigstop = 17, kSigchld = 20 };
constexpr uint32_t kIgnoredByDefault = bit(16) | bit(19) | bit(20) | bit(23) | bit(28) | bit(29);
constexpr uint32_t kStopByDefault = bit(17) | bit(18) | bit(21) | bit(22);
constexpr int32_t kOnStack = 1, kRestart = 2, kResetHandler = 4, kNoChildWait = 0x20, kNoDefer = 0x10, kWantInfo = 0x40;
constexpr uint64_t kDefault = 0, kIgnore = 1;  // handlers

struct Action {
  uint64_t handler, trampoline;
  uint32_t mask;
  int32_t flags;
};
Action g_actions[32];               // guarded by g_lock
std::atomic<uint32_t> g_no_effect;  // signals whose action is to do nothing

// The frame a handler gets: Darwin's arm64 layouts.
struct SigInfo {
  int32_t signo, err, code, pid;
  uint32_t uid;
  int32_t status;
  uint64_t address, value;
  int64_t band;
  uint64_t reserved[7];
};
static_assert(sizeof(SigInfo) == 104);
struct AltStack {
  uint64_t sp, size;
  int32_t flags, reserved;
};
constexpr int32_t kStackInUse = 1, kStackDisabled = 4;
struct Context {
  int32_t on_stack;
  uint32_t mask;
  AltStack stack;
  uint64_t link, machine_size, machine;
};
static_assert(sizeof(Context) == 56);
struct MachineContext {
  uint64_t fault_address;
  uint32_t esr, exception;
  threads::GuestState state;
  std::array<uint64_t, 2> q[32];
  uint32_t fpsr, fpcr;
  uint64_t reserved;
};
static_assert(sizeof(MachineContext) == 816);
struct alignas(16) Frame {
  SigInfo info;
  uint64_t gap;
  Context context;
  uint64_t gap2;
  MachineContext machine;
};
static_assert(offsetof(Frame, context) == 112 && offsetof(Frame, machine) == 176);

uint32_t deliverable(const ThreadHost& th) {
  return (th.pending.load() | proc::pending_signals().load()) & ~th.signal_mask & ~g_no_effect.load();
}

// Makes the thread enter `action`'s handler. False: its stack is not usable.
bool push_frame(ThreadHost& th, int signal, const Action& action, const SigInfo& info, uint32_t mask_after,
                const idw::GuestFault* fault = nullptr) {
  idw::GuestCpu& cpu = *th.cpu;
  constexpr uint64_t kRedZone = 128;
  const bool alternate = (action.flags & kOnStack) && th.alt_stack_size && !th.on_alt_stack;
  const uint64_t top = alternate ? th.alt_stack + th.alt_stack_size : cpu.sp() - kRedZone;
  const uint64_t at = (top - sizeof(Frame)) & ~uint64_t{15};
  Frame f{};
  f.info = info;
  f.context.on_stack = th.on_alt_stack;
  f.context.mask = mask_after;
  f.context.stack = {th.alt_stack, th.alt_stack_size,
                     (th.alt_stack_size ? 0 : kStackDisabled) | (th.on_alt_stack ? kStackInUse : 0), 0};
  f.context.machine_size = sizeof(MachineContext);
  f.context.machine = at + offsetof(Frame, machine);
  threads::GuestState& s = f.machine.state;
  for (unsigned i = 0; i < 29; ++i) s.x[i] = cpu.x(i);
  s.fp = cpu.x(29);
  s.lr = cpu.x(30);
  s.sp = cpu.sp();
  s.pc = cpu.pc();
  s.cpsr = cpu.pstate();
  for (unsigned i = 0; i < 32; ++i) f.machine.q[i] = cpu.q(i);
  f.machine.fpsr = cpu.fpsr();
  f.machine.fpcr = cpu.fpcr();
  if (fault) {
    constexpr uint32_t kDataAbort = 0x24u << 26, kInstructionAbort = 0x20u << 26, kWrite = 1u << 6;
    f.machine.fault_address = fault->address;
    if (fault->kind == idw::GuestFault::Kind::kMemory) f.machine.esr = kDataAbort | (fault->write ? kWrite : 0);
    if (fault->kind == idw::GuestFault::Kind::kNoExecute) f.machine.esr = kInstructionAbort;
  }
  if (!trap::copy_out(at, &f, sizeof f)) return false;

  constexpr uint64_t kTraditional = 1, kFlavor = 30;
  th.signal_mask = (mask_after | action.mask | (action.flags & kNoDefer ? 0 : bit(signal))) & ~kUnblockable;
  if (alternate) th.on_alt_stack = true;
  cpu.set_x(30, cpu.pc());
  cpu.set_x(0, action.handler);
  cpu.set_x(1, action.flags & kWantInfo ? kFlavor : kTraditional);
  cpu.set_x(2, static_cast<uint64_t>(signal));
  cpu.set_x(3, at);
  cpu.set_x(4, at + offsetof(Frame, context));
  cpu.set_x(5, 0);
  cpu.set_sp(at);
  cpu.set_pc(action.trampoline);
  return true;
}

// With g_lock held, after a change of g_actions.
void note_actions(uint32_t* ignored, bool* no_zombies) {
  uint32_t none = 0, chosen = 0;
  for (int signal = 1; signal < 32; ++signal) {
    const uint64_t handler = g_actions[signal].handler;
    if (handler == kIgnore) chosen |= bit(signal);
    if (handler == kIgnore || (handler == kDefault && (kIgnoredByDefault & bit(signal)))) none |= bit(signal);
  }
  g_no_effect.store(none);
  *ignored = chosen;
  *no_zombies = (chosen & bit(kSigchld)) || (g_actions[kSigchld].flags & kNoChildWait);
}
void set_action(int signal, const Action& action) {
  uint32_t ignored;
  bool no_zombies;
  {
    Guard guard;
    g_actions[signal] = action;
    note_actions(&ignored, &no_zombies);
  }
  proc::set_ignored(ignored, no_zombies);
}
Action action_of(int signal) {
  Guard guard;
  return g_actions[signal];
}

[[noreturn]] void die_of(ThreadHost* th, int signal, const char* how) {
  constexpr uint32_t kWithReport = bit(3) | bit(4) | bit(5) | bit(6) | bit(7) | bit(8) | bit(10) | bit(11) | bit(12);
  logf("ikernel: process %d ends by signal %d%s", proc::self_pid(), signal, how);
  if ((kWithReport & bit(signal)) && th && th->cpu) idw::ikernel::crash_report::write(*th->cpu);
  idw::ikernel::end_by_signal(signal);
}

// The call starts again.
void rewind(ThreadHost& th) {
  if (!std::exchange(th.can_restart, false)) return;
  th.cpu->set_x(0, th.restart_x0);
  th.cpu->set_pc(th.cpu->pc() - 4);
}

void deliver(ThreadHost& th) {
  while (const uint32_t ready = deliverable(th)) {
    const int signal = __builtin_ctz(ready) + 1;
    proc::SignalInfo sender{0, proc::self_pid(), proc::cred().ruid, 0};
    if (!(th.pending.fetch_and(~bit(signal)) & bit(signal)) && !proc::take_signal(signal, &sender)) continue;
    const Action action = action_of(signal);
    if (action.handler == kIgnore) continue;
    if (action.handler == kDefault) {
      if (kIgnoredByDefault & bit(signal)) continue;
      if (kStopByDefault & bit(signal)) {
        proc::stop_by_signal(signal);
        continue;
      }
      die_of(&th, signal, "");
    }
    if (action.flags & kResetHandler) set_action(signal, {});
    const uint32_t mask = th.has_saved_mask ? th.saved_mask : th.signal_mask;
    th.has_saved_mask = false;
    if (action.flags & kRestart) rewind(th);
    th.can_restart = false;
    SigInfo info{};
    info.signo = signal;
    info.code = sender.code;
    info.pid = sender.pid;
    info.uid = sender.uid;
    info.status = sender.status;
    if (!push_frame(th, signal, action, info, mask)) die_of(&th, kSigill, ": no stack for a handler");
  }
  rewind(th);  // no handler ran
  if (std::exchange(th.has_saved_mask, false)) th.signal_mask = th.saved_mask;
}

void before_guest(idw::GuestCpu& cpu) {
  ThreadHost* const th = t_self;
  if (!th || !needs_attention(th)) return;
  // A suspension after the last look halts the CPU, which has not started yet.
  do {
    th->outside = 1;
    for (;;) {
      if (thread_ending()) return cpu.stop();
      if (const uint32_t count = th->suspend_count.load()) futex::wait_word(&th->suspend_count, count, -1);
      else if (const uint32_t all = proc::suspension().load()) futex::wait_word(&proc::suspension(), all, -1);
      else break;
    }
    th->outside = 0;
    deliver(*th);
  } while (proc::suspension().load());
}

uint64_t ticks_until(uint64_t at) {
  const uint64_t now = commpage::absolute_time();
  return at > now ? at - now : 0;
}

void* signal_main(void*) {
  std::atomic<uint32_t>* const word = proc::events_word();
  for (;;) {
    const uint32_t seen = word->load();
    int64_t limit = -1;
    if (uint64_t at = g_timer_at.load()) {
      const uint64_t left = ticks_until(at);
      if (!left) {
        const uint64_t interval = g_timer_interval.load();
        if (g_timer_at.compare_exchange_strong(at, interval ? at + interval : 0))
          proc::send_signal(proc::self_pid(), kSigalrm, {0, proc::self_pid(), 0, 0});
        continue;
      }
      limit = static_cast<int64_t>(left / 3 * 125) + 1000;
    }
    if (proc::suspension().load()) idw::GuestCpu::interrupt_all();
    for (uint32_t left = proc::pending_signals().load(); left; left &= left - 1) {
      const int signal = __builtin_ctz(left) + 1;
      if (signal == kSigkill) die_of(nullptr, signal, "");
      bool fatal = false, unused = false;
      {
        Guard guard;
        const auto it = std::find_if(g_threads.begin(), g_threads.end(), [&](const ThreadHost* th) {
          return !(th->signal_mask & bit(signal)) && !__atomic_load_n(&th->terminating, __ATOMIC_ACQUIRE);
        });
        if (it == g_threads.end()) continue;  // waits for a thread that lets it through
        const bool none = g_no_effect.load() & bit(signal);
        if (none) unused = true;
        else if (g_actions[signal].handler == kDefault && !(kStopByDefault & bit(signal))) fatal = true;
        else interrupt(**it);
      }
      proc::SignalInfo info;
      if (unused) proc::take_signal(signal, &info);
      if (fatal && proc::take_signal(signal, &info)) die_of(nullptr, signal, "");
    }
    shm::wait(word, seen, limit);
  }
}

Sys sigaction(const uint64_t* a) {
  const int signal = static_cast<int>(a[0]);
  if (signal < 1 || signal > 31) return Sys::fail(d::EINVAL_);
  const Action old = action_of(signal);
  if (a[1]) {
    Action action;
    if (!trap::copy_in(&action, a[1], sizeof action)) return Sys::fail(d::EFAULT_);
    if (signal == kSigkill || signal == kSigstop) return Sys::fail(d::EINVAL_);
    action.mask &= ~kUnblockable;
    // One that came while it had no effect is not for the new handler.
    if ((g_no_effect.load() & bit(signal)) && !(t_self->signal_mask & bit(signal))) {
      proc::SignalInfo unused;
      proc::take_signal(signal, &unused);
    }
    set_action(signal, action);
  }
  if (a[2]) {
    struct {
      uint64_t handler;
      uint32_t mask;
      int32_t flags;
    } const out{old.handler, old.mask, old.flags};
    if (!trap::copy_out(a[2], &out, sizeof out)) return Sys::fail(d::EFAULT_);
  }
  return Sys::ok();
}

Sys sigprocmask(ThreadHost& th, const uint64_t* a) {
  const uint32_t old = th.signal_mask;
  if (a[1]) {
    uint32_t set;
    if (!trap::copy_in(&set, a[1], sizeof set)) return Sys::fail(d::EFAULT_);
    uint32_t mask;
    switch (static_cast<int>(a[0])) {
      case 1: mask = old | set; break;
      case 2: mask = old & ~set; break;
      case 3: mask = set; break;
      default: return Sys::fail(d::EINVAL_);
    }
    th.signal_mask = mask & ~kUnblockable;
  }
  if (a[2] && !trap::copy_out(a[2], &old, sizeof old)) return Sys::fail(d::EFAULT_);
  return Sys::ok();
}

Sys sigaltstack(ThreadHost& th, const uint64_t* a) {
  const AltStack old{th.alt_stack, th.alt_stack_size,
                     (th.alt_stack_size ? 0 : kStackDisabled) | (th.on_alt_stack ? kStackInUse : 0), 0};
  if (a[0]) {
    constexpr uint64_t kSmallest = 32768;
    AltStack next;
    if (!trap::copy_in(&next, a[0], sizeof next)) return Sys::fail(d::EFAULT_);
    if (th.on_alt_stack) return Sys::fail(d::EPERM_);
    if (next.flags & ~kStackDisabled) return Sys::fail(d::EINVAL_);
    if (next.flags & kStackDisabled) next = {};
    else if (next.size < kSmallest) return Sys::fail(d::ENOMEM_);
    th.alt_stack = next.sp;
    th.alt_stack_size = next.size;
  }
  if (a[1] && !trap::copy_out(a[1], &old, sizeof old)) return Sys::fail(d::EFAULT_);
  return Sys::ok();
}

Sys sigsuspend(ThreadHost& th, uint32_t mask) {
  if (!th.has_saved_mask) th.saved_mask = th.signal_mask;
  th.has_saved_mask = true;
  th.signal_mask = mask & ~kUnblockable;
  static std::atomic<uint32_t> never;
  threads::BlockingGuard blocking;
  bool interrupted = false;
  while (!interrupted) shm::wait(&never, 0, -1, &interrupted);
  return Sys::fail(d::EINTR_);
}

Sys sigwait(ThreadHost& th, const uint64_t* a) {
  uint32_t set;
  if (!trap::copy_in(&set, a[0], sizeof set)) return Sys::fail(d::EFAULT_);
  if (!(set &= ~kUnblockable)) return Sys::fail(d::EINVAL_);
  std::atomic<uint32_t>* const word = proc::events_word();
  for (bool interrupted = false;;) {
    const uint32_t seen = word->load();
    if (const uint32_t ready = (th.pending.load() | proc::pending_signals().load()) & set) {
      const int32_t signal = __builtin_ctz(ready) + 1;
      proc::SignalInfo unused;
      if (!(th.pending.fetch_and(~bit(signal)) & bit(signal)) && !proc::take_signal(signal, &unused)) continue;
      return trap::copy_out(a[1], &signal, sizeof signal) ? Sys::ok() : Sys::fail(d::EFAULT_);
    }
    if (interrupted) return Sys::fail(d::EINTR_);
    threads::BlockingGuard blocking;
    shm::wait(word, seen, -1, &interrupted);
  }
}

Sys pthread_kill(uint32_t port, int signal) {
  if (signal < 0 || signal > 31) return Sys::fail(d::EINVAL_);
  Guard guard;
  ThreadHost* const th = find(port);
  if (!th) return Sys::fail(d::ESRCH_);
  if (signal && g_actions[signal].handler != kIgnore) {
    th->pending.fetch_or(bit(signal));
    interrupt(*th);
  }
  return Sys::ok();
}

struct TimeValue {
  int64_t seconds;
  int32_t microseconds, reserved;
};
constexpr uint64_t kTicksPerMicrosecond = 24;
TimeValue time_value(uint64_t ticks) {
  const uint64_t us = (ticks + kTicksPerMicrosecond - 1) / kTicksPerMicrosecond;
  return {static_cast<int64_t>(us / 1000000), static_cast<int32_t>(us % 1000000), 0};
}

// (which, new, old)
Sys setitimer(int which, uint64_t next, uint64_t old) {
  if (which < 0 || which > 2) return Sys::fail(d::EINVAL_);
  TimeValue values[2]{};  // interval, value
  if (old) {
    const uint64_t at = which ? 0 : g_timer_at.load();
    const TimeValue now[2] = {time_value(at ? g_timer_interval.load() : 0), time_value(at ? ticks_until(at) : 0)};
    if (!trap::copy_out(old, now, sizeof now)) return Sys::fail(d::EFAULT_);
  }
  if (!next) return Sys::ok();
  if (!trap::copy_in(values, next, sizeof values)) return Sys::fail(d::EFAULT_);
  const auto ticks = [](const TimeValue& t) {
    return (static_cast<uint64_t>(t.seconds) * 1000000 + static_cast<uint64_t>(t.microseconds)) * kTicksPerMicrosecond;
  };
  if (which) {
    ILOG(kMissing, "ikernel: missing: setitimer(%d)", which);
    return Sys::ok();
  }
  const uint64_t value = ticks(values[1]);
  g_timer_interval = ticks(values[0]);
  g_timer_at = value ? commpage::absolute_time() + value : 0;
  std::atomic<uint32_t>* const word = proc::events_word();
  word->fetch_add(1);
  shm::futex_wake_all(word);
  return Sys::ok();
}

}  // namespace

bool guest_signal_has_pending(ThreadHost* th) { return th && deliverable(*th); }

bool needs_attention(ThreadHost* th) {
  return th && (deliverable(*th) || th->suspend_count.load() || proc::suspension().load() || th->has_saved_mask || th->can_restart ||
                __atomic_load_n(&th->terminating, __ATOMIC_ACQUIRE));
}

void signals_init() {
  g_no_effect = kIgnoredByDefault;
  futex::set_interrupt_check([] { return thread_ending() || guest_signal_has_pending(t_self); });
  idw::GuestCpu::set_hook(before_guest);
}
uint32_t signals_ignored() {
  uint32_t ignored = 0;
  for (int signal = 1; signal < 32; ++signal)
    if (action_of(signal).handler == kIgnore) ignored |= bit(signal);
  return ignored;
}
void signals_adopt(uint32_t ignored, uint32_t mask) {
  t_self->signal_mask = mask & ~kUnblockable;
  for (int signal = 1; signal < 32; ++signal)
    if (ignored & bit(signal)) set_action(signal, {kIgnore, 0, 0, 0});
}
void start_signal_thread() {
  if (!start_kernel_thread(signal_main)) fatal("cannot start the signal thread");
}

int fault_signal(const idw::GuestFault& fault, int* code) {
  using Kind = idw::GuestFault::Kind;
  *code = 1;
  switch (fault.kind) {
    case Kind::kUndefined: return kSigill;
    case Kind::kBreakpoint: return kSigtrap;
    default: break;
  }
  // Mapped but protected: XNU's KERN_PROTECTION_FAILURE.
  idw::guest_space::Extent e;
  return idw::guest_space::extent(fault.address, &e) && e.start <= fault.address ? kSigbus : kSigsegv;
}
bool deliver_fault(ThreadHost* th, const idw::GuestFault& fault) {
  if (!th) return false;
  int code;
  const int signal = fault_signal(fault, &code);
  const Action action = action_of(signal);
  if (action.handler <= kIgnore || (th->signal_mask & bit(signal))) return false;
  if (action.flags & kResetHandler) set_action(signal, {});
  SigInfo info{};
  info.signo = signal;
  info.code = code;
  info.address = fault.address;
  return push_frame(*th, signal, action, info, th->signal_mask, &fault);
}

bool signal_return(ThreadHost* th, const uint64_t* a) {
  constexpr uint32_t kSetAltStack = 0x40000000, kResetAltStack = 0x80000000;
  if (!a[0]) {
    const auto style = static_cast<uint32_t>(a[1]);
    if (style == kSetAltStack) th->on_alt_stack = true;
    if (style == kResetAltStack) th->on_alt_stack = false;
    return false;
  }
  Context context;
  MachineContext machine;
  if (!trap::copy_in(&context, a[0], sizeof context) || !trap::copy_in(&machine, context.machine, sizeof machine)) {
    logf("ikernel: sigreturn with a bad context");
    return false;
  }
  idw::GuestCpu& cpu = *th->cpu;
  const threads::GuestState& s = machine.state;
  constexpr uint32_t kConditions = 0xF0000000;
  for (unsigned i = 0; i < 29; ++i) cpu.set_x(i, s.x[i]);
  cpu.set_x(29, s.fp);
  cpu.set_x(30, s.lr);
  cpu.set_sp(s.sp);
  cpu.set_pc(s.pc);
  cpu.set_pstate((cpu.pstate() & ~kConditions) | (s.cpsr & kConditions));
  for (unsigned i = 0; i < 32; ++i) cpu.set_q(i, machine.q[i]);
  cpu.set_fp_state(machine.fpsr, machine.fpcr);
  th->on_alt_stack = context.on_stack;
  th->signal_mask = context.mask & ~kUnblockable;
  return true;
}

bool signal_call(ThreadHost* th, int number, const uint64_t* a, Sys* out) {
  using namespace gen;
  switch (number) {
    case B_kill: {
      const int error = proc::kill(static_cast<int32_t>(a[0]), static_cast<int>(a[1]));
      *out = {error};
      return true;
    }
    case B_pid_suspend: case B_pid_resume:
      *out = {proc::suspend(static_cast<int32_t>(a[0]), number == B_pid_suspend)};
      return true;
    case B_sigaction: *out = sigaction(a); return true;
    case B_sigprocmask: case B___pthread_sigmask: *out = sigprocmask(*th, a); return true;
    case B_sigpending: {
      const uint32_t set = (th->pending.load() | proc::pending_signals().load()) & th->signal_mask;
      *out = trap::copy_out(a[0], &set, sizeof set) ? Sys::ok() : Sys::fail(d::EFAULT_);
      return true;
    }
    case B_sigaltstack: *out = sigaltstack(*th, a); return true;
    case B_sigsuspend: case B_sigsuspend_nocancel: *out = sigsuspend(*th, static_cast<uint32_t>(a[0])); return true;
    case B___sigwait: case B___sigwait_nocancel: *out = sigwait(*th, a); return true;
    case B___pthread_kill: *out = pthread_kill(static_cast<uint32_t>(a[0]), static_cast<int>(a[1])); return true;
    case B___disable_threadsignal:
      th->signal_mask = ~kUnblockable;
      *out = Sys::ok();
      return true;
    case B___pthread_canceled:  // nothing cancels threads: only the question gets an error
      *out = a[0] ? Sys::ok() : Sys::fail(d::EINVAL_);
      return true;
    case B_setitimer: *out = setitimer(static_cast<int>(a[0]), a[1], a[2]); return true;
    case B_getitimer: *out = setitimer(static_cast<int>(a[0]), 0, a[1]); return true;
    default: return false;
  }
}

}  // namespace idroid