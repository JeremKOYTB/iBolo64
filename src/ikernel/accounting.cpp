// SPDX-License-Identifier: GPL-3.0-or-later
//
// Layouts and answers follow iDroid's kernel/bsd_misc.cpp and bsd.cpp (GPL-3.0-or-later).

#include "ikernel/accounting.h"

#include <windows.h>

#include <algorithm>
#include <atomic>
#include <cstring>
#include <string>
#include <vector>

#include "base/log.h"
#include "ikernel/code_signature.h"
#include "ikernel/commpage.h"
#include "kernel/gen/trap_names.inc"
#include "kernel/ipc.h"
#include "vm/guest_space.h"
#include "xnu/proc.h"
#include "xnu/shm.h"
#include "xnu/trap.h"

namespace idw::ikernel::accounting {
namespace {

using namespace idroid::gen;
using files::Result;
namespace ipc = idroid::ipc;
namespace proc = idroid::proc;
namespace shm = idroid::shm;
namespace space = guest_space;
using idroid::mig::Kobj;

constexpr int kEperm = 1, kEsrch = 3, kEintr = 4, kEnomem = 12, kEfault = 14, kEinval = 22, kEnotsup = 45;

struct Session {  // auditinfo_addr_t
  int32_t user;
  uint32_t mask[2];
  uint8_t terminal[24];
  int32_t id;  // 0: free
  uint64_t flags;
};
static_assert(sizeof(Session) == 48);
constexpr int32_t kFirstSession = 100000;

struct Table {
  shm::Lock lock;
  int32_t next_session;
  std::atomic<uint64_t> next_coalition;
  std::atomic<uint64_t> next_interval;
  Session sessions[256];
};
Table* g_table;

template <typename T>
Result give(uint64_t to, const T& value) {
  return {space::copy_out(to, &value, sizeof value) ? 0 : kEfault};
}
bool is_root() { return proc::cred().euid == 0; }

// With the lock held.
Session* find(int32_t id) {
  for (Session& s : g_table->sessions)
    if (s.id == id) return &s;
  return nullptr;
}
Session* find_or_add(int32_t id) {
  if (Session* s = find(id)) return s;
  Session* s = find(0);
  if (!s) {
    // The oldest one that no process is in.
    std::vector<int32_t> used;
    for (const int32_t pid : proc::pids()) used.push_back(proc::asid_of_pid(pid));
    for (Session& old : g_table->sessions)
      if (std::find(used.begin(), used.end(), old.id) == used.end() && (!s || old.id < s->id)) s = &old;
  }
  if (s) {
    *s = {};
    s->id = id;
    s->user = -1;
  }
  return s;
}

Result give_session(int32_t id, uint64_t to, uint64_t size) {
  Session copy{};
  {
    shm::Hold hold(g_table->lock);
    const Session* const s = find(id);
    if (!s) return {kEinval};
    copy = *s;
  }
  return {space::copy_out(to, &copy, std::min<uint64_t>(size, sizeof copy)) ? 0 : kEfault};
}

// auditon(command, data, size)
Result audit_control(const uint64_t* a) {
  enum : uint32_t { kOfProcess = 28, kOfSession = 32, kGetFlags = 39, kSetFlags = 40 };
  const auto command = static_cast<uint32_t>(a[0]);
  const uint64_t data = a[1], size = static_cast<uint32_t>(a[2]);
  switch (command) {
    case kOfSession: {
      int32_t id = 0;
      if (!data || size < sizeof(Session)) return {kEinval};
      if (!space::copy_in(&id, data + 36, sizeof id)) return {kEfault};
      return give_session(id ? id : proc::asid(), data, size);
    }
    case kOfProcess: {
      int32_t pid = 0;
      if (!data || size < 44) return {kEinval};
      if (!space::copy_in(&pid, data, sizeof pid)) return {kEfault};
      return give_session(proc::asid_of_pid(pid), data + 4, size - 4);
    }
    case kGetFlags: case kSetFlags: {
      uint64_t flags = 0;
      if (!data || size < sizeof flags) return {kEinval};
      if (command == kSetFlags && !space::copy_in(&flags, data, sizeof flags)) return {kEfault};
      {
        shm::Hold hold(g_table->lock);
        if (command == kSetFlags) {
          if (Session* s = find_or_add(proc::asid())) s->flags = flags;
          return {};
        }
        if (const Session* s = find(proc::asid())) flags = s->flags;
      }
      return give(data, flags);
    }
    default: return {};
  }
}

// setaudit_addr(information, size)
Result set_session(const uint64_t* a) {
  Session wanted;
  if (!a[0] || a[1] < sizeof wanted) return {kEinval};
  if (!space::copy_in(&wanted, a[0], sizeof wanted)) return {kEfault};
  const bool fresh = wanted.id == -1 || wanted.id == 0;
  {
    shm::Hold hold(g_table->lock);
    if (fresh) wanted.id = ++g_table->next_session;
    Session* const s = find_or_add(wanted.id);
    if (!s) return {kEnomem};
    *s = wanted;
  }
  proc::set_asid(wanted.id);
  return fresh ? give(a[0], wanted) : Result{};
}

Result session_port(int32_t id, uint64_t to) {
  const uint32_t name = ipc::kobject_port(Kobj::kAuditSession, static_cast<uint64_t>(id > 0 ? id : proc::asid()));
  if (!to) return {0, name};
  const Result r = give(to, name);
  if (r.error) ipc::port_deallocate(name);
  return r;
}
Result join_session(uint32_t name) {
  uint64_t id = 0;
  if (ipc::kobject_of(name, &id) == Kobj::kAuditSession && id) proc::set_asid(static_cast<int32_t>(id));
  return {0, static_cast<uint64_t>(proc::asid())};
}

// coalition(operation, id, flags)
Result coalition(const uint64_t* a) {
  constexpr uint64_t kCreate = 1;
  if (a[0] != kCreate || !a[1]) return {};
  return give(a[1], g_table->next_coalition.fetch_add(1));
}

uint64_t in_100ns(const FILETIME& t) { return static_cast<uint64_t>(t.dwHighDateTime) << 32 | t.dwLowDateTime; }

// coalition_info(flavor, id, buffer, size)
Result coalition_info(const uint64_t* a) {
  constexpr uint32_t kUsage = 1, kSetName = 2, kSetEfficiency = 3;
  uint64_t id, size;
  if (!is_root()) return {kEperm};
  if (!space::copy_in(&id, a[1], sizeof id) || !space::copy_in(&size, a[3], sizeof size)) return {kEfault};
  uint64_t usage[45] = {};  // struct coalition_resource_usage
  for (const int32_t pid : proc::pids()) {
    uint64_t ids[2] = {};
    proc::coalition_of_pid(pid, ids);
    if (ids[0] != id && ids[1] != id) continue;
    ++usage[0];
    const HANDLE process = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, static_cast<DWORD>(proc::host_pid_of(pid)));
    if (!process) continue;
    FILETIME created, ended, kernel, user;
    if (GetProcessTimes(process, &created, &ended, &kernel, &user))
      usage[3] += (in_100ns(kernel) + in_100ns(user)) * commpage::kFrequency / 10000000;
    CloseHandle(process);
  }
  if (!usage[0]) return {kEsrch};
  if (a[0] == kSetName || a[0] == kSetEfficiency) return {kEnotsup};
  if (a[0] != kUsage) return {kEinval};
  usage[23] = 7;  // classes of service
  size = std::min<uint64_t>(size, sizeof usage);
  if (a[2] && !space::copy_out(a[2], usage, size)) return {kEfault};
  return give(a[3], size);
}

// Tells the scheduler of deadlines, which nothing here acts on. A joinable one is a port.
Result work_interval(const uint64_t* a) {
  enum : uint32_t { kCreateOld = 1, kCreate = 4, kGetFlags = 9 };
  struct Parameters {
    uint64_t id;
    uint32_t port, flags;
  } p{};
  switch (static_cast<uint32_t>(a[0])) {
    case kCreate: {
      if (!a[2] || a[3] < sizeof p) return {kEinval};
      if (!space::copy_in(&p, a[2], sizeof p)) return {kEfault};
      p.id = g_table->next_interval.fetch_add(1) + 1;
      p.port = p.flags & 1 ? ipc::kobject_port(Kobj::kWorkInterval, p.flags) : 0;
      const Result r = give(a[2], p);
      if (r.error && p.port) ipc::port_deallocate(p.port);
      return r;
    }
    case kGetFlags: {
      uint64_t flags = 0;
      p.port = static_cast<uint32_t>(a[1]);
      if (!a[2] || a[3] < sizeof p || ipc::kobject_of(p.port, &flags) != Kobj::kWorkInterval) return {kEinval};
      p.flags = static_cast<uint32_t>(flags);
      return give(a[2], p);
    }
    case kCreateOld: return {kEnotsup};
    default: return {};
  }
}

// The count in the low 56 bits, the kern_return_t above, never an errno.
Result eventlink_result(uint64_t kr, uint64_t count) { return {0, kr << 56 | (count & 0x00FFFFFFFFFFFFFFull)}; }

// (port, wait count, [signal count,] deadline, clock, option)
Result eventlink_wait(const uint64_t* a, bool signal) {
  constexpr uint64_t kNoWait = 1;
  const uint64_t deadline = a[signal ? 3 : 2], now = idw::ikernel::commpage::absolute_time();
  int64_t ns = -1;
  if ((a[signal ? 5 : 4] & kNoWait) || (deadline && deadline <= now)) ns = 0;
  else if (deadline && (deadline - now) / 3 < INT64_MAX / 125) ns = static_cast<int64_t>((deadline - now) / 3 * 125) + 1;
  uint64_t count = a[1];
  const uint64_t kr = ipc::eventlink_wait(static_cast<uint32_t>(a[0]), &count, signal, ns);
  return eventlink_result(kr, count);
}

// task_read_for_pid(target, pid, name): a port that task_info() takes.
Result task_for_reading(const uint64_t* a) {
  const auto pid = static_cast<int32_t>(a[1]);
  const auto fail = [&](int error) {
    give(a[2], uint32_t{0});
    return Result{error};
  };
  if (!pid) return fail(kEperm);
  if (static_cast<uint32_t>(a[0]) != ipc::kTaskName) return fail(kEinval);
  const int task = pid > 0 ? proc::task_of_pid(pid) : -1;
  if (task < 0) return fail(kEsrch);
  if (!is_root() && pid != proc::self_pid()) return fail(kEperm);
  const uint32_t name = ipc::kobject_port(Kobj::kTaskInfo, static_cast<uint64_t>(static_cast<uint32_t>(pid)) << 32 |
                                                               static_cast<uint32_t>(task));
  const Result r = give(a[2], name);
  if (r.error) ipc::port_deallocate(name);
  return r;
}

std::string text_at(uint64_t address) {
  std::string out;
  char c;
  while (address && out.size() < 512 && space::copy_in(&c, address + out.size(), 1) && c) out += c;
  return out;
}

Result priority(const uint64_t* a, bool set) {
  constexpr uint64_t kRole = 6;
  int32_t role = static_cast<int32_t>(a[2]);
  if (a[0] != kRole) return {};
  if (set) return {proc::set_task_role_of_pid(static_cast<int32_t>(a[1]), role) ? 0 : kEsrch};
  return proc::task_role_of_pid(static_cast<int32_t>(a[1]), &role) ? Result{0, static_cast<uint64_t>(role)} : Result{kEsrch};
}

}  // namespace

void init() {
  if (!shm::root(g_table)) return;
  g_table->next_session = kFirstSession;
  g_table->next_coalition = 100;
  Session& first = g_table->sessions[0];
  first.id = kFirstSession;
  first.user = -1;
  first.flags = 1;  // the initial one
}

int32_t user_of_session(int32_t session) {
  shm::Hold hold(g_table->lock);
  const Session* const s = find(session);
  return s ? s->user : -1;
}

bool call(int number, const uint64_t* a, Result* result) {
  const auto done = [result](Result r) {
    *result = r;
    return true;
  };
  switch (number) {
    case B_audit: return done({!is_root() ? kEperm : a[1] > 32767 ? kEinval : 0});  // no trail is kept
    case B_auditon: return done(audit_control(a));
    case B_setaudit_addr: return done(set_session(a));
    case B_getaudit_addr: {
      const Result r = a[1] ? give_session(proc::asid(), a[0], a[1]) : Result{};
      return done(r);
    }
    case B_getauid: return done(give(a[0], user_of_session(proc::asid())));
    case B_setauid: {
      int32_t user;
      if (!is_root()) return done({kEperm});
      if (!space::copy_in(&user, a[0], sizeof user)) return done({kEfault});
      shm::Hold hold(g_table->lock);
      Session* const s = find_or_add(proc::asid());
      if (s) s->user = user;
      return done({s ? 0 : kEnomem});
    }
    case B_audit_session_self: return done(session_port(0, 0));
    case B_audit_session_port: return done(a[1] ? session_port(static_cast<int32_t>(a[0]), a[1]) : Result{kEfault});
    case B_audit_session_join: return done(join_session(static_cast<uint32_t>(a[0])));

    case B_coalition: return done(coalition(a));
    case B_coalition_info: return done(coalition_info(a));
    case B_coalition_policy_set: return done({});
    case B_work_interval_ctl: return done(work_interval(a));
    case B_mach_eventlink_signal: return done(eventlink_result(ipc::eventlink_signal(static_cast<uint32_t>(a[0])), 0));
    case B_mach_eventlink_wait_until: return done(eventlink_wait(a, false));
    case B_mach_eventlink_signal_wait_until: return done(eventlink_wait(a, true));

    case B_identitysvc: {
      // Workers wait for questions of the kernel's, of which there are none.
      constexpr uint64_t kWorker = 2;
      if (a[0] != kWorker) return done({});
      static std::atomic<uint32_t> never;
      for (bool interrupted = false;; ) {
        shm::wait(&never, 0, -1, &interrupted);
        if (interrupted) return done({kEintr});
      }
    }
    case B_task_read_for_pid: return done(task_for_reading(a));
    case B_task_inspect_for_pid: return done({kEperm});
    case B_getpriority: return done(priority(a, false));
    case B_setpriority: return done(priority(a, true));
    case B_getdtablesize: return done({0, 1000});
    case B_thread_selfcounts: {
      const std::vector<uint8_t> zeros(std::min<uint64_t>(a[2], 4096));
      return done({zeros.empty() || space::copy_out(a[1], zeros.data(), zeros.size()) ? 0 : kEfault});
    }
    case B_os_fault_with_payload:
      logf("ikernel: process %d reports a fault, reason %llu/%#llx: %s", proc::self_pid(), static_cast<unsigned long long>(a[0]),
           static_cast<unsigned long long>(a[1]), text_at(a[4]).c_str());
      return done({});
    // The volumes are where they are.
    case B_mount: case B_unmount: case B_fmount: case B_funmount:
      logf("ikernel: %s is not done: %s", idroid::trap::bsd_name(number),
           number == B_mount ? text_at(a[1]).c_str() : number == B_unmount ? text_at(a[0]).c_str() : "");
      return done({});
    default: return false;
  }
}

}  // namespace idw::ikernel::accounting
