// SPDX-License-Identifier: GPL-3.0-or-later
//
// The dispatch rules follow iDroid's kernel/trap.cpp (GPL-3.0-or-later), with the
// JIT's registers in place of a Linux signal context.

#include "ikernel/trap.h"

#include <windows.h>

#include <algorithm>
#include <atomic>
#include <string>

#include "base/log.h"
#include "ikernel/accounting.h"
#include "ikernel/async_files.h"
#include "ikernel/commpage.h"
#include "ikernel/crash_report.h"
#include "ikernel/exec.h"
#include "ikernel/files.h"
#include "ikernel/futex.h"
#include "ikernel/identity.h"
#include "ikernel/necp.h"
#include "ikernel/poll.h"
#include "ikernel/process.h"
#include "ikernel/semaphores.h"
#include "ikernel/sockets.h"
#include "ikernel/system.h"
#include "ikernel/threads.h"
#include "kernel/gen/trap_names.inc"
#include "kernel/ipc.h"
#include "kernel/kevent.h"
#include "kernel/psynch.h"
#include "vm/guest_space.h"
#include "xnu/commpage.h"
#include "xnu/proc.h"
#include "xnu/shm.h"
#include "xnu/signals.h"
#include "xnu/threads.h"
#include "xnu/trap.h"

namespace idw::ikernel {
namespace {

namespace space = guest_space;

// Darwin errno values and system call numbers.
constexpr int kEnoent = 2, kEintr = 4, kEnomem = 12, kEfault = 14, kEinval = 22, kEtimedout = 60, kEnosys = 78;
constexpr int kSysExit = 1, kSysFork = 2, kSysWait4 = 7, kSysMunmap = 73,
              kSysMprotect = 74, kSysMmap = 197, kSysThreadCreate = 360, kSysThreadTerminate = 361,
              kSysThreadRegister = 366, kSysThreadSelfid = 372, kSysUlockWait = 515,
              kSysUlockWake = 516, kSysTerminateWithPayload = 520, kSysAbortWithPayload = 521,
              kSysFaultWithPayload = 529, kSysUlockWait2 = 544;
constexpr int kSigabrt = 6, kSigkill = 9;
constexpr uint64_t kMapShared = 1, kMapFixed = 0x10, kMapAnon = 0x1000;
constexpr int32_t kArmAbsoluteTime = -3, kArmContinuousTime = -4;

using files::Result;

Result sys_mmap(uint64_t address, uint64_t size, uint32_t prot, uint64_t flags, int fd, uint64_t offset) {
  if (!(flags & kMapAnon)) return files::map(address, size, prot, flags, fd, offset);
  if (!size) return {kEinval};
  const bool fixed = flags & kMapFixed;
  if (fixed && (address & (space::kPage - 1))) return {kEinval};
  const uint64_t at = space::map(address, size, prot & 7, fixed, flags & kMapShared);
  if (!at) return {kEnomem};
  if (fixed) GuestCpu::invalidate_all(at, space::round_up(size));
  return {0, at};
}

// The low byte of the operation is the type: 1 compare and wait, 2 unfair lock, 3 and 4 the same
// shared between processes, 5 and 6 compare and wait on 64 bits, private and shared.
Result ulock_result(uint32_t operation, int error, uint64_t value = 0) {
  constexpr uint32_t kNoErrno = 0x01000000;
  if (error && (operation & kNoErrno)) return {0, static_cast<uint64_t>(-static_cast<int64_t>(error))};
  return {error, value};
}
bool ulock_shared(uint32_t type) { return type == 3 || type == 4 || type == 6; }

Result ulock_wait(uint32_t operation, uint64_t address, uint64_t value, uint64_t timeout_ns) {
  const uint32_t type = operation & 0xFF;
  if (type < 1 || type > 6) return ulock_result(operation, kEinval);
  const bool wide = type >= 4, unfair = type == 2 || type == 4;
  uint32_t left = 0;
  idroid::threads::BlockingGuard blocking;
  switch (futex::wait(address, wide ? 8 : 4, wide ? value : static_cast<uint32_t>(value), ulock_shared(type),
                      timeout_ns ? static_cast<int64_t>(std::min<uint64_t>(timeout_ns, INT64_MAX)) : -1, &left)) {
    case futex::Result::kTimeout: return ulock_result(operation, kEtimedout);
    case futex::Result::kFault: return ulock_result(operation, kEfault);
    case futex::Result::kNoSlot: return ulock_result(operation, kEnomem);
    case futex::Result::kInterrupted: return ulock_result(operation, kEintr);
    default: return ulock_result(operation, 0, unfair ? left : 0);
  }
}

Result ulock_wake(uint32_t operation, uint64_t address) {
  constexpr uint32_t kWakeAll = 0x100;
  const uint32_t type = operation & 0xFF;
  if (type < 1 || type > 6) return ulock_result(operation, kEinval);
  const uint32_t n = futex::wake(address, ulock_shared(type), operation & kWakeAll ? UINT32_MAX : 1);
  return ulock_result(operation, n ? 0 : kEnoent);
}

void report_reason(const char* what, uint64_t space_of_reason, uint64_t code, uint64_t text) {
  std::string reason;
  char c;
  while (text && reason.size() < 1024 && space::copy_in(&c, text + reason.size(), 1) && c) reason += c;
  logf("ikernel: process %d %s, reason %llu/%#llx: %s", idroid::proc::self_pid(), what,
       static_cast<unsigned long long>(space_of_reason), static_cast<unsigned long long>(code), reason.c_str());
}

// (condition, mutex, has a time limit, relative, seconds, nanoseconds): nanosleep() and old
// condition variables, on Mach semaphores.
idroid::trap::Sys semaphore_sleep(const uint64_t* a) {
  using idroid::trap::Sys;
  namespace ipc = idroid::ipc;
  constexpr uint64_t kTimedOut = 49, kAborted = 14;
  const auto condition = static_cast<uint32_t>(a[0]), mutex = static_cast<uint32_t>(a[1]);
  if (mutex) ipc::semaphore_signal(mutex, false);
  int64_t ns = -1;
  if (a[2]) {
    const int64_t seconds = std::clamp<int64_t>(static_cast<int64_t>(a[4]), 0, INT64_MAX / 1000000000 - 1);
    ns = seconds * 1000000000 + std::clamp<int64_t>(static_cast<int64_t>(a[5]), 0, 999999999);
  }
  if (!condition) {
    static std::atomic<uint32_t> never;
    idroid::threads::BlockingGuard blocking;
    const uint64_t end = commpage::absolute_time() + static_cast<uint64_t>(std::max<int64_t>(ns, 0)) / 125 * 3;
    for (;;) {
      const uint64_t now = commpage::absolute_time();
      if (ns >= 0 && now >= end) return Sys::fail(kEtimedout);
      bool interrupted = false;
      idroid::shm::wait(&never, 0, ns < 0 ? -1 : static_cast<int64_t>((end - now) / 3 * 125) + 1, &interrupted);
      if (interrupted) return Sys::fail(kEintr);
    }
  }
  const uint64_t result = ipc::semaphore_wait(condition, ns);
  return result ? Sys::fail(result == kTimedOut ? kEtimedout : result == kAborted ? kEintr : kEinval) : Sys::ok();
}

// kqueues, the workqueue and what goes with them.
bool events_call(GuestCpu& cpu, int number, const uint64_t* a, Result* result) {
  using namespace idroid::gen;
  namespace kevent = idroid::kevent;
  namespace threads = idroid::threads;
  idroid::trap::Ctx context{&cpu, idroid::self_thread()};
  idroid::trap::Sys r;
  if (idroid::signal_call(context.th, number, a, &r) || idroid::psynch::call(number, a, &r)) {
    *result = {r.error, r.value, r.second};
    return true;
  }
  switch (number) {
    case B_kqueue: case B_guarded_kqueue_np: r = kevent::kqueue_create(); break;
    case B_kevent: r = kevent::kevent(context, 363, a); break;
    case B_kevent64: r = kevent::kevent(context, 369, a); break;
    case B_kevent_qos: r = kevent::kevent(context, 374, a); break;
    case B_kevent_id: r = kevent::kevent(context, 375, a); break;
    case B_kqueue_workloop_ctl: r = kevent::workloop_ctl(a); break;
    case B_workq_kernreturn: r = threads::workq_kernreturn(context, a); break;
    case B_bsdthread_ctl: {
      constexpr uint64_t kMaxParallelism = 0x800;  // the others set hints
      if (a[0] == kMaxParallelism) r.value = commpage::cpu_count();
      break;
    }
    case B___semwait_signal: case B___semwait_signal_nocancel: r = semaphore_sleep(a); break;
    default: return false;
  }
  *result = {r.error, r.value, r.second};
  return true;
}

Result bsd(GuestCpu& cpu, int number, const uint64_t* a) {
  Result file_result;
  if (files::call(number, a, &file_result) || sockets::call(number, a, &file_result) || poll::call(number, a, &file_result) || necp::call(number, a, &file_result) || identity::call(number, a, &file_result) ||
      system::call(number, a, &file_result) || exec::call(number, a, &file_result) ||
      accounting::call(number, a, &file_result) || semaphores::call(number, a, &file_result) ||
      async_files::call(number, a, &file_result))
    return file_result;
  if (events_call(cpu, number, a, &file_result)) return file_result;
  if (number == idroid::gen::B_map_with_linking_np) return {kEnosys};  // dyld then does it itself
  switch (number) {
    case kSysExit:
      end_process(static_cast<int>(a[0] & 0xFF));
    case kSysFork: {
      const ForkResult r = fork_process(cpu);
      return {r.error, r.pid, r.child ? 1u : 0u};
    }
    case kSysWait4: case idroid::gen::B_wait4_nocancel: {
      if (a[1] && !space::accessible(a[1], sizeof(int32_t), true)) return {kEfault};
      uint32_t pid;
      int32_t status = 0;
      if (int error = wait_process(static_cast<int32_t>(a[0]), static_cast<uint32_t>(a[2]), &pid, &status))
        return {error};
      if (pid && a[1]) space::copy_out(a[1], &status, sizeof status);
      return {0, pid};
    }
    case kSysAbortWithPayload:
      report_reason("aborts", a[0], a[1], a[4]);
      crash_report::write(cpu);
      end_by_signal(kSigabrt);
    case kSysTerminateWithPayload:
      if (static_cast<int32_t>(a[0]) <= 0) return {kEinval};
      if (static_cast<int32_t>(a[0]) != idroid::proc::self_pid())
        return {idroid::proc::kill(static_cast<int32_t>(a[0]), kSigkill)};
      report_reason("ends itself", a[1], a[2], a[5]);
      crash_report::write(cpu);
      end_by_signal(kSigkill);
    case kSysFaultWithPayload:
      report_reason("reports a fault", a[0], a[1], a[4]);
      return {};
    case kSysMmap:
      return sys_mmap(a[0], a[1], static_cast<uint32_t>(a[2]), a[3], static_cast<int>(a[4]), a[5]);
    case kSysMunmap:
      if (!space::unmap(a[0], a[1])) return {kEinval};
      GuestCpu::invalidate_all(a[0], a[1]);
      return {};
    case kSysMprotect:
      if (!space::protect(a[0], a[1], static_cast<uint32_t>(a[2]) & 7)) return {kEinval};
      GuestCpu::invalidate_all(a[0], a[1]);
      return {};
    case idroid::gen::B_mincore: {
      if (a[0] + a[1] < a[0]) return {kEinval};
      constexpr uint8_t kInMemory = 1, kNothing = 0x80;
      for (uint64_t page = a[0] & ~(space::kPage - 1), to = a[2]; page < a[0] + a[1]; page += space::kPage, ++to) {
        const uint8_t state = space::accessible(page, 1, false) ? kInMemory : kNothing;
        if (!space::copy_out(to, &state, sizeof state)) return {kEfault};
      }
      return {};
    }
    case kSysThreadRegister: {
      uint64_t features = 0;
      const int error = threads::register_process(a, &features);
      return {error, features};
    }
    case kSysThreadCreate: {
      uint64_t pthread = 0;
      const int error = threads::create(a, &pthread);
      return {error, pthread};
    }
    case kSysThreadTerminate:
      threads::terminate(cpu, a);
      return {};
    case kSysThreadSelfid:
      return {0, GetCurrentThreadId()};
    case kSysUlockWait:
      return ulock_wait(static_cast<uint32_t>(a[0]), a[1], a[2], static_cast<uint32_t>(a[3]) * uint64_t{1000});
    case kSysUlockWait2:
      return ulock_wait(static_cast<uint32_t>(a[0]), a[1], a[2], a[3]);
    case kSysUlockWake:
      return ulock_wake(static_cast<uint32_t>(a[0]), a[1]);
    default: {
      static std::atomic<uint64_t> told[10];  // each once in a program
      const auto n = static_cast<uint32_t>(number);
      if (n >= 640 || !(told[n / 64].fetch_or(1ull << n % 64) & 1ull << n % 64))
        logf("ikernel: missing system call %d (%s)", number, idroid::trap::bsd_name(number));
      return {kEnosys};
    }
  }
}

// Calls that a handler with SA_RESTART starts again.
bool restartable(int number) {
  using namespace idroid::gen;
  switch (number) {
    case B_wait4: case B_wait4_nocancel: case B_waitid: case B_waitid_nocancel:
    case B_read: case B_read_nocancel: case B_readv: case B_readv_nocancel: case B_write: case B_write_nocancel:
    case B_writev: case B_writev_nocancel: case B_accept: case B_accept_nocancel: case B_recvfrom:
    case B_recvfrom_nocancel: case B_recvmsg: case B_recvmsg_nocancel: case B_sendto: case B_sendto_nocancel:
    case B_sendmsg: case B_sendmsg_nocancel: return true;
    default: return false;
  }
}

// While it exists the thread's registers hold still. At the end, whatever waits for the thread
// is seen to before guest code goes on.
struct Outside {
  explicit Outside(GuestCpu& cpu) : cpu(cpu), th(idroid::self_thread()) {
    if (th) th->outside = 1;
  }
  ~Outside() {
    if (!th) return;
    th->outside = 0;
    if (idroid::needs_attention(th)) cpu.interrupt();
  }
  GuestCpu& cpu;
  idroid::ThreadHost* th;
};

}  // namespace

void trap(GuestCpu& cpu, uint32_t, void* context) {
  Process& process = *static_cast<Process*>(context);
  const uint64_t number = cpu.x(16);

  // The time traps use a 32-bit call number in w16.
  if (static_cast<int32_t>(number) == kArmAbsoluteTime || static_cast<int32_t>(number) == kArmContinuousTime) {
    cpu.set_x(0, commpage::absolute_time());
    return;
  }
  if (number == 0x80000000ull) {
    switch (static_cast<uint32_t>(cpu.x(3))) {
      case 2:
        cpu.set_thread_pointer(cpu.x(0));
        break;
      case 3:
        cpu.set_x(0, cpu.thread_pointer());
        break;
      default:
        logf("ikernel: missing platform call %llu", static_cast<unsigned long long>(cpu.x(3)));
        break;
    }
    return;
  }
  const Outside outside(cpu);
  if (static_cast<int64_t>(number) < 0) {
    uint64_t a[9];
    for (unsigned i = 0; i < 9; ++i) a[i] = cpu.x(i);
    const int trap = static_cast<int>(-static_cast<int64_t>(number));
    idroid::trap::Ctx context_of_call{&cpu, idroid::self_thread()};
    const uint64_t result = idroid::trap::mach(context_of_call, trap, a);
    if (process.log)
      logf("[mach] %d/%lu %s(%#llx, %#llx, %#llx, %#llx) = %#llx", idroid::proc::self_pid(), GetCurrentThreadId(), idroid::trap::mach_name(trap),
           static_cast<unsigned long long>(a[0]), static_cast<unsigned long long>(a[1]),
           static_cast<unsigned long long>(a[2]), static_cast<unsigned long long>(a[3]),
           static_cast<unsigned long long>(result));
    cpu.set_x(0, result);
    return;
  }

  const bool indirect = number == 0;
  uint64_t a[8];
  for (unsigned i = 0; i < 8; ++i) a[i] = cpu.x(i + indirect);
  const int call = static_cast<int>(indirect ? cpu.x(0) : number);
  if (call == idroid::gen::B_sigreturn) {
    if (idroid::signal_return(outside.th, a)) return;
  }
  const uint64_t first = cpu.x(0);
  const Result result = call == idroid::gen::B_sigreturn ? Result{} : bsd(cpu, call, a);
  if (result.error == kEintr && restartable(call)) {
    outside.th->can_restart = true;
    outside.th->restart_x0 = first;
  }
  if (process.log)
    logf("[trap] %d/%lu %s(%#llx, %#llx, %#llx) = %s%#llx", idroid::proc::self_pid(), GetCurrentThreadId(), idroid::trap::bsd_name(call), static_cast<unsigned long long>(a[0]),
            static_cast<unsigned long long>(a[1]), static_cast<unsigned long long>(a[2]),
            result.error ? "errno " : "",
            static_cast<unsigned long long>(result.error ? result.error : result.value));
  if (result.error) {
    cpu.set_x(0, static_cast<uint64_t>(result.error));
    cpu.set_pstate(cpu.pstate() | GuestCpu::kCarry);
  } else {
    cpu.set_x(0, result.value);
    cpu.set_x(1, result.second);
    cpu.set_pstate(cpu.pstate() & ~GuestCpu::kCarry);
  }
}

}  // namespace idw::ikernel
