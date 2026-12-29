// SPDX-License-Identifier: GPL-3.0-or-later
//
// The process's pool of threads for libdispatch. The rules (admission, reuse, the layout of a
// worker's stack, what the upcall gets) are those of iDroid's kernel/threads.cpp (GPL-3.0-or-later).

#include <algorithm>
#include <atomic>
#include <memory>
#include <new>

#include "darwin.h"
#include "ikernel/commpage.h"
#include "ikernel/threads.h"
#include "kernel/ipc.h"
#include "kernel/kevent.h"
#include "kernel/workqueue_pending.h"
#include "lock.h"
#include "log.h"
#include "signals.h"
#include "threads.h"
#include "vm.h"
#include "wrappers/guest_cpu.h"

namespace idroid::threads {

Registration g_reg;

namespace {

namespace d = darwin;
using trap::Sys;

constexpr uint64_t kStackSize = 512 * 1024;
constexpr uint64_t kPthreadOffset = 12 * 1024;
constexpr uint64_t kEventCount = 16, kEventSize = 72, kEventData = 32 * 1024;
constexpr int kMaxConstrained = 64, kMaxThreads = 512;
constexpr uint32_t kNewInterface = 0x00040000, kHasQos = 0x00004000, kTsdSet = 0x00200000, kReuse = 0x00020000,
                   kCooperative = 0x01000000;
constexpr uint64_t kManager = ~uint64_t{0};  // `serving` of the event manager

struct Worker {
  uint64_t stack;  // a guard page, the stack, the pthread_t
  uint32_t port;
  std::atomic<uint32_t> wake{0};
  Request request{};
  Worker* next_idle = nullptr;
  uint64_t serving = 0;      // the workloop
  bool constrained = false;  // counted in g_constrained while it runs its request
  bool blocked = false;      // for now not counted in g_running
};
thread_local Worker* t_worker = nullptr;

Lock g_lock;  // guards what follows, but for the atomics
Worker* g_idle = nullptr;
int g_workers = 0;
int g_constrained = 0;
std::atomic<int> g_running{0};  // constrained ones that do not sleep
constinit PendingRequests g_pending{};
constinit EventOverflow<kevent::kMaxKqs> g_overflow{};
std::atomic<int> g_waiting{0};            // requests in the two
std::atomic<bool> g_event_requested[2];  // for a manager: [1]
std::atomic<bool> g_manager_busy{false};

int most_running() {
  return std::clamp(static_cast<int>(idw::ikernel::commpage::cpu_count()), 2, kMaxConstrained);
}
bool may_run_constrained() { return g_constrained < kMaxConstrained && g_running.load() < most_running(); }

void count_waiting() { g_waiting.store(static_cast<int>(g_pending.size() + g_overflow.size())); }

void take_on(Worker& w, const Request& request) {
  w.request = request;
  w.constrained = request.constrained();
  w.blocked = false;
  if (w.constrained) {
    ++g_constrained;
    ++g_running;
  }
}
void put_down(Worker& w) {
  if (!w.constrained) return;
  --g_constrained;
  if (!w.blocked) --g_running;
  w.constrained = w.blocked = false;
}

bool take_waiting(Request* out) {
  if (!g_pending.size() && !g_overflow.size()) return false;
  const bool found = g_overflow.pop(g_pending, may_run_constrained(), *out, g_event_requested);
  count_waiting();
  return found;
}

void wake(Worker* w) {
  w->wake.store(1);
  shm::futex_wake_one(&w->wake);
}

// ---- entering the guest ----

struct Entry {
  uint64_t x[6];
  uint64_t sp, tsd;
};

// Prepares _pthread_wqthread's arguments. Events go below the pthread_t and their data below them.
// `changes`, from a worker that returns, are applied first. False when there is no event to give.
bool prepare(Worker& w, uint32_t flags, bool reuse, Entry* out, uint64_t changes = 0, int count = 0) {
  const uint64_t self = w.stack + vm::kPage + kStackSize + kPthreadOffset;
  const uint64_t list = self - kEventCount * kEventSize;
  Entry e{{self, w.port, w.stack + vm::kPage, 0, 0, 0}, self & ~uint64_t{15}, self + g_reg.tsd_offset};
  int events = 0;
  uint64_t data = 0, left = 0;
  if (flags & kFlagWorkloop) {
    data = list - kEventData - 16;
    const uint64_t id = w.serving ? w.serving : w.request.wl_id;
    events = kevent::workloop_collect(id, changes, count, list, data, kEventData, &left, reuse && w.serving == id, w.port);
    w.serving = events > 0 ? id : 0;
    if (events <= 0) return false;
  } else if (flags & kFlagKevent) {
    const bool manager = flags & kFlagManager;
    data = list - kEventData;
    if (manager && w.serving != kManager && g_manager_busy.exchange(true)) {
      g_event_requested[1] = false;  // the busy one looks again when it is done
      return false;
    }
    g_event_requested[manager] = false;
    if (manager) w.serving = kManager;
    bool pending = false;
    events = kevent::workq_collect(changes, count, list, data, kEventData, &left, manager, manager ? nullptr : &pending);
    if (pending) kevent_request(false);
    if (events <= 0) {
      if (manager) {
        w.serving = 0;
        g_manager_busy = false;
        if (kevent::workq_pending(true)) kevent_request(true);
      }
      return false;
    }
  } else if (count) {
    kevent::workq_apply(changes, count);
  }
  if (events) {
    e.x[3] = list;
    e.x[5] = static_cast<uint64_t>(events);
    e.sp = (data + left) & ~uint64_t{15};
  }
  e.x[4] = flags | kTsdSet | (reuse ? kReuse : 0);
  *out = e;
  return true;
}

void enter(idw::GuestCpu& cpu, const Entry& e) {
  for (unsigned i = 0; i < 31; ++i) cpu.set_x(i, i < 6 ? e.x[i] : 0);
  cpu.set_x(18, e.tsd);
  cpu.set_thread_pointer(e.tsd);
  cpu.set_sp(e.sp);
  cpu.set_pc(g_reg.wqthread);
  const uint32_t port = self_thread()->thread_port;
  if (!trap::copy_out(e.tsd + g_reg.mach_thread_self_offset, &port, sizeof port))
    logf("ikernel: a worker has no memory for its thread port");
}

// Sleeps until start() hands the worker a request.
void park(Worker& w) {
  {
    Hold hold(g_lock);
    put_down(w);
    Request request;
    if (take_waiting(&request)) return take_on(w, request);
    w.wake.store(0);
    w.next_idle = g_idle;
    g_idle = &w;
  }
  while (!w.wake.load()) shm::wait(&w.wake, 0, -1);
}

void worker_main(idw::GuestCpu& cpu, void* argument) {
  Worker& w = *static_cast<Worker*>(argument);
  t_worker = &w;
  thread_prepare(cpu, w.port);
  Entry e;
  while (!prepare(w, w.request.upcall_flags, false, &e)) park(w);
  enter(cpu, e);
}

Worker* new_worker() {
  uint64_t stack = 0x170000000;
  const uint64_t size = vm::kPage + kStackSize + kPthreadOffset + g_reg.pthread_size;
  constexpr uint32_t kAnywhere = 1;
  if (vm::map_anon(&stack, size, 0, kAnywhere, 3)) return nullptr;
  vm::protect(stack, vm::kPage, 0);
  auto w = std::make_unique<Worker>();
  w->stack = stack;
  w->port = ipc::kobject_port(mig::Kobj::kThread, 0);
  return w.release();
}

// With the lock held: gives the request to a worker that sleeps or to a new one, or lets it wait.
void start(const Request& request) {
  if (request.constrained() && !may_run_constrained()) {
    if (!g_pending.push(request)) logf("ikernel: a workqueue request is lost: too many wait");
    count_waiting();
    // A worker may have gone to sleep in between without seeing the request.
    if (!may_run_constrained()) return;
    g_pending.undo_constrained_push();
    count_waiting();
  }
  if (Worker* const w = g_idle) {
    g_idle = w->next_idle;
    take_on(*w, request);
    return wake(w);
  }
  if (g_workers >= kMaxThreads) {
    g_overflow.push(g_pending, request);
    return count_waiting();
  }
  Worker* const w = new_worker();
  if (!w) return logf("ikernel: no memory for a worker");
  take_on(*w, request);
  if (idw::ikernel::threads::start(worker_main, w)) {
    ++g_workers;
    return;
  }
  logf("ikernel: cannot start a worker");
  put_down(*w);
  delete w;
}

Request request_of(uint64_t priority) {
  const auto qos = qos_nice::decode_workq_request_qos(priority);
  Request r;
  r.upcall_flags = kNewInterface | kHasQos | (qos.upcall_qos & 0xFFF);
  if (priority & qos_nice::kPrioOvercommitFlag) r.upcall_flags |= kFlagOvercommit;
  if (priority & qos_nice::kPrioCooperativeFlag) r.upcall_flags |= kCooperative;
  r.sched_qos = qos.sched_qos;
  return r;
}

// A worker is done with its request: gives it more events at once if there are any, else lets it
// sleep, and starts it anew.
Sys give_back(trap::Ctx& c, uint64_t changes, int count, uint32_t kind) {
  Worker* const w = t_worker;
  if (!w) return Sys::fail(d::EINVAL_);
  Entry e;
  bool ready = kind && prepare(*w, w->request.upcall_flags | kind, true, &e, changes, count);
  while (!ready) {
    park(*w);
    ready = prepare(*w, w->request.upcall_flags, true, &e);
  }
  enter(*c.cpu, e);
  return Sys::ok(e.x[0], e.x[1]);
}

}  // namespace

void kevent_request(bool manager) {
  if ((manager && g_manager_busy.load()) || g_event_requested[manager].load()) return;
  Request r;
  r.upcall_flags = kNewInterface | kFlagKevent | (manager ? kFlagManager : kHasQos | qos_nice::kQosDefault);
  r.sched_qos = manager ? 0 : qos_nice::kQosDefault;
  Hold hold(g_lock);
  if (!g_event_requested[manager].exchange(true)) start(r);
}

void workloop_request(uint64_t id, int32_t priority) {
  const auto qos = qos_nice::decode_workq_request_qos(static_cast<uint32_t>(priority));
  Request r;
  r.upcall_flags = kNewInterface | kHasQos | qos.upcall_qos | kFlagKevent | kFlagWorkloop;
  r.wl_id = id;
  r.sched_qos = qos.sched_qos;
  Hold hold(g_lock);
  start(r);
}

void worker_exit() {
  Worker* const w = std::exchange(t_worker, nullptr);
  if (!w) return;
  Hold hold(g_lock);
  put_down(*w);
  --g_workers;
  delete w;
  Request r;
  if (take_waiting(&r)) start(r);
}

void reset_after_fork() {
  new (&g_lock) Lock();
  t_worker = nullptr;
  g_idle = nullptr;
  g_workers = g_constrained = 0;
  g_running = 0;
  g_pending.clear();
  g_overflow.clear();
  g_waiting = 0;
  g_event_requested[0] = g_event_requested[1] = false;
  g_manager_busy = false;
}

BlockingGuard::BlockingGuard() : active(t_worker && t_worker->constrained && !t_worker->blocked) {
  if (!active) return;
  t_worker->blocked = true;
  --g_running;
  if (!g_waiting.load()) return;
  Hold hold(g_lock);
  Request r;
  if (take_waiting(&r)) start(r);
}
BlockingGuard::~BlockingGuard() {
  if (!active) return;
  t_worker->blocked = false;
  ++g_running;
}

// workq_kernreturn(operation, item, count, priority)
Sys workq_kernreturn(trap::Ctx& c, const uint64_t* a) {
  switch (static_cast<uint32_t>(a[0])) {
    case 0x020: case 0x030: {  // threads wanted
      const Request r = request_of(a[3]);
      Hold hold(g_lock);
      for (int i = 0; i < static_cast<int>(a[2]); ++i) start(r);
      return Sys::ok();
    }
    // The calling worker is done, with changes to make to its events.
    case 0x004: return give_back(c, 0, 0, 0);
    case 0x040: return give_back(c, a[1], static_cast<int>(a[2]), kFlagKevent);
    case 0x100: return give_back(c, a[1], static_cast<int>(a[2]), kFlagWorkloop | kFlagKevent);
    // New interface, the manager's priority, dispatch offsets, "should this pool shrink?".
    case 0x010: case 0x080: case 0x400: case 0x200: return Sys::ok();
    default:
      ILOG(kMissing, "ikernel: missing workq_kernreturn operation %#llx", static_cast<unsigned long long>(a[0]));
      return Sys::fail(d::ENOTSUP_);
  }
}

}  // namespace idroid::threads
