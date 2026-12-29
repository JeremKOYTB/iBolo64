// SPDX-License-Identifier: GPL-3.0-or-later

#include "ikernel/process.h"

#include <windows.h>
#include <winternl.h>

#include <algorithm>
#include <set>
#include <vector>

#include "base/world.h"
#include "ikernel/async_files.h"
#include "ikernel/channels.h"
#include "ikernel/file_table.h"
#include "ikernel/futex.h"
#include "kernel/kevent.h"
#include "kernel/iokit.h"
#include "kernel/iosurface.h"
#include "kernel/psynch.h"
#include "xnu/fd_events.h"
#include "xnu/gpu.h"
#include "xnu/proc.h"
#include "xnu/shm.h"
#include "xnu/signals.h"
#include "xnu/threads.h"

namespace idw::ikernel {
namespace {

constexpr int kEintr = 4, kEagain = 35, kEchild = 10;
constexpr uint32_t kNoHang = 1;

// ntdll's process cloning, which has no Win32 wrapper.
struct CloneInformation {
  ULONG length;
  HANDLE process;
  HANDLE thread;
  CLIENT_ID client;
  BYTE image_information[64];  // SECTION_IMAGE_INFORMATION
};
constexpr ULONG kInheritHandles = 2;
constexpr NTSTATUS kCloneParent = 0, kCloneChild = 297;  // STATUS_PROCESS_CLONED
using CloneProcess = NTSTATUS(NTAPI*)(ULONG, PSECURITY_DESCRIPTOR, PSECURITY_DESCRIPTOR, HANDLE,
                                      CloneInformation*);

// Its handle keeps the Windows process id from being used again.
struct Child {
  int32_t pid;
  uint32_t host_pid;
  HANDLE process;
};
SRWLOCK g_lock = SRWLOCK_INIT;
std::vector<Child> g_children;

struct Guard {
  Guard() { AcquireSRWLockExclusive(&g_lock); }
  ~Guard() { ReleaseSRWLockExclusive(&g_lock); }
};

}  // namespace

ForkResult fork_process(GuestCpu& cpu) {
  static const auto clone = reinterpret_cast<CloneProcess>(
      reinterpret_cast<void*>(GetProcAddress(GetModuleHandleW(L"ntdll.dll"), "RtlCloneUserProcess")));
  if (!clone) return {kEagain};
  const int32_t pid = idroid::proc::fork_begin();
  if (!pid) return {kEagain};
  CloneInformation information{};
  information.length = sizeof information;
  NTSTATUS status = kCloneParent;
  std::vector<uint32_t> channels;  // of each open file, once
  const bool child = world::stop_and_clone(GuestCpu::interrupt_all, [&] {
    std::set<const files::File*> seen;
    for (const files::Listed& open : files::open_files())
      if (open.file->channel && seen.insert(open.file.get()).second) channels.push_back(open.file->channel);
    for (const uint32_t id : channels) channels::hold_for(idroid::proc::task_of_pid(pid), id);
    status = clone(kInheritHandles, nullptr, nullptr, nullptr, &information);
    return status == kCloneChild;
  });
  if (child) {
    cpu.after_fork_child();
    futex::after_fork_child();
    async_files::reset_after_fork();
    g_children.clear();  // the parent's
    idroid::proc::fork_child(pid);
    channels::after_fork_child(channels);
    idroid::threads_after_fork_child();
    idroid::fd_events::close_queues();
    idroid::kevent::reset_after_fork();
    idroid::iokit::reset_after_fork();
    idroid::psynch::reset_after_fork();
    idroid::iosurface::reset_after_fork();
    idroid::gpu::reset_after_fork();
    idroid::threads::reset_after_fork();
    idroid::start_signal_thread();
    return {0, true, 0};
  }
  if (status != kCloneParent) {
    idroid::proc::fork_failed(pid);
    return {kEagain};
  }
  CloseHandle(information.thread);
  const auto host_pid = static_cast<uint32_t>(reinterpret_cast<uintptr_t>(information.client.UniqueProcess));
  idroid::proc::fork_started(pid, host_pid);
  add_child(pid, host_pid, information.process);
  return {0, false, static_cast<uint32_t>(pid)};
}

void add_child(int32_t pid, uint32_t host_pid, void* process) {
  Guard guard;
  g_children.push_back({pid, host_pid, process});
}

int wait_process(int32_t which, uint32_t options, uint32_t* pid, int32_t* status) {
  *pid = 0;
  std::atomic<uint32_t>* const events = idroid::proc::events_word();
  for (;;) {
    const uint32_t seen = events->load();
    idroid::proc::check_children();
    idroid::proc::Ended ended;
    if (!idroid::proc::reap(which, false, &ended)) return kEchild;
    if (ended.pid) {
      *pid = static_cast<uint32_t>(ended.pid);
      *status = ended.status;
      Guard guard;
      const auto it = std::find_if(g_children.begin(), g_children.end(), [&](const Child& c) { return c.pid == ended.pid; });
      if (it == g_children.end()) return 0;
      futex::forget_process(it->host_pid);
      CloseHandle(it->process);
      g_children.erase(it);
      return 0;
    }
    if (options & kNoHang) return 0;
    constexpr int64_t kSecond = 1000000000;  // one that is ended from outside does not tell
    idroid::threads::BlockingGuard blocking;
    bool interrupted = false;
    idroid::shm::wait(events, seen, kSecond, &interrupted);
    if (interrupted && events->load() == seen) return kEintr;
  }
}
void yield_processor() { SwitchToThread(); }

namespace {
[[noreturn]] void end(int32_t status, UINT code) {
  world::stop_for_exit(GuestCpu::interrupt_all);
  idroid::proc::exited(status);
  futex::forget_process(GetCurrentProcessId());
  TerminateProcess(GetCurrentProcess(), code);
  __builtin_trap();
}
}  // namespace

void end_process(int code) { end((code & 0xFF) << 8, static_cast<UINT>(code)); }
void end_by_signal(int signal) { end(signal & 0x7F, 128 + static_cast<UINT>(signal)); }
}  // namespace idw::ikernel
