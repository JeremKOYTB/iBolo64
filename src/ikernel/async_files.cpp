// SPDX-License-Identifier: GPL-3.0-or-later
//
// Layouts and answers follow iDroid's kernel/bsd_aio.cpp (GPL-3.0-or-later). As there, a request
// is carried out by the thread that makes it, and its outcome is kept until aio_return().

#include "ikernel/async_files.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <new>
#include <vector>

#include "base/log.h"
#include "kernel/gen/trap_names.inc"
#include "vm/guest_space.h"
#include "xnu/proc.h"
#include "xnu/shm.h"

namespace idw::ikernel::async_files {
namespace {

using namespace idroid::gen;
using files::Result;
namespace shm = idroid::shm;

constexpr int kEintr = 4, kEio = 5, kEbadf = 9, kEfault = 14, kEinval = 22, kEspipe = 29, kEagain = 35, kEinprogress = 36;
constexpr size_t kMaxRequests = 256;
constexpr int kMaxListed = 16;  // AIO_LISTIO_MAX
constexpr uint64_t kAllDone = 1, kNotCanceled = 4;
constexpr uint64_t kGetFlags = 3, kAppend = 8;
constexpr int64_t kSecond = 1000000000;

struct Notification {  // struct sigevent
  int32_t kind, signal;
  uint64_t value, function, attributes;
};
constexpr int kNone = 0, kSignal = 1;

struct Block {  // struct aiocb
  int32_t fd, pad0;
  int64_t offset;
  uint64_t buffer, size;
  int32_t priority, pad1;
  Notification notification;
  int32_t operation, pad2;
};
static_assert(sizeof(Block) == 80);

enum class Kind { kRead, kWrite, kSync };

struct Request {
  uint64_t block;  // its address, which names the request
  uint64_t order;
  int32_t fd;
  bool done;
  int error;
  int64_t value;
};

shm::Lock g_lock;  // guards the next two
std::vector<Request> g_requests;
uint64_t g_order;
std::atomic<uint32_t> g_completions{0};

Request* find(uint64_t block) {
  for (Request& r : g_requests)
    if (r.block == block) return &r;
  return nullptr;
}

int check(const Notification& n) {
  if (n.kind == kNone) return 0;
  if (n.kind == kSignal) return n.signal > 0 && n.signal < 32 && n.signal != 9 && n.signal != 17 ? 0 : kEinval;
  static std::atomic<bool> told;
  if (!told.exchange(true)) logf("ikernel: missing notification %d of asynchronous files", n.kind);
  return kEinval;
}

void notify(const Notification& n) {
  if (n.kind == kSignal) idroid::proc::kill(idroid::proc::self_pid(), n.signal);
}

// Until every earlier request on the descriptor is complete.
void wait_for_earlier(int32_t fd, uint64_t order) {
  for (;;) {
    uint32_t seen;
    {
      shm::Hold hold(g_lock);
      if (std::none_of(g_requests.begin(), g_requests.end(),
                       [&](const Request& r) { return !r.done && r.fd == fd && r.order < order; }))
        return;
      seen = g_completions.load();
    }
    shm::wait(&g_completions, seen, -1);
  }
}

Result transfer(const Block& block, Kind kind) {
  Result r;
  const uint64_t fd = static_cast<uint32_t>(block.fd);
  if (kind == Kind::kSync) {
    const uint64_t a[8] = {fd};
    files::call(B_fsync, a, &r);
    return r;
  }
  uint64_t a[8] = {fd, kGetFlags};
  files::call(B_fcntl, a, &r);
  if (r.error) return r;
  const bool append = kind == Kind::kWrite && (r.value & kAppend);
  a[1] = block.buffer;
  a[2] = block.size;
  a[3] = static_cast<uint64_t>(block.offset);
  files::call(kind == Kind::kRead ? B_pread : append ? B_write : B_pwrite, a, &r);
  return r;
}

// The error of making the request; that of carrying it out goes to `*outcome` too.
int submit(uint64_t address, const Block& block, Kind kind, int* outcome = nullptr) {
  if (kind != Kind::kSync && (block.offset < 0 || block.size > INT32_MAX || !block.buffer)) return kEinval;
  uint64_t order;
  {
    shm::Hold hold(g_lock);
    if (find(address) || g_requests.size() >= kMaxRequests) return kEagain;
    order = ++g_order;
    g_requests.push_back({address, order, block.fd, false, 0, -1});
  }
  if (kind == Kind::kSync) wait_for_earlier(block.fd, order);
  const Result r = transfer(block, kind);
  const bool refused = r.error == kEbadf || r.error == kEspipe;
  {
    shm::Hold hold(g_lock);
    const auto own = std::find_if(g_requests.begin(), g_requests.end(), [&](const Request& q) { return q.order == order; });
    if (refused) {
      g_requests.erase(own);
    } else {
      own->done = true;
      own->error = r.error;
      own->value = r.error ? -1 : static_cast<int64_t>(r.value);
    }
    g_completions.fetch_add(1);
  }
  shm::futex_wake_all(&g_completions);
  if (outcome) *outcome = r.error;
  return refused ? r.error : 0;
}

Result start(uint64_t address, Kind kind) {
  Block block;
  if (!address || !guest_space::copy_in(&block, address, sizeof block)) return {kEfault};
  if (const int error = check(block.notification)) return {error};
  if (const int error = submit(address, block, kind)) return {error};
  notify(block.notification);
  return {};
}

Result sync(uint32_t flag, uint64_t address) {
  constexpr uint32_t kSync = 0x80, kDataSync = 0x400000;
  if (flag && flag != kSync && flag != kDataSync) return {kEinval};
  return start(address, Kind::kSync);
}

Result error_of(uint64_t address) {
  shm::Hold hold(g_lock);
  const Request* const r = find(address);
  if (!r) return {kEinval};
  return {0, static_cast<uint64_t>(r->done ? r->error : kEinprogress)};
}

Result take(uint64_t address) {
  shm::Hold hold(g_lock);
  const Request* const r = find(address);
  if (!r) return {kEinval};
  if (!r->done) return {kEinprogress};
  const int64_t value = r->value;
  g_requests.erase(g_requests.begin() + (r - g_requests.data()));
  return {0, static_cast<uint64_t>(value)};
}

Result cancel(int32_t fd, uint64_t address) {
  const uint64_t a[8] = {static_cast<uint32_t>(fd), kGetFlags};
  Result flags;
  files::call(B_fcntl, a, &flags);
  if (flags.error) return {kEbadf};
  if (address) {
    Block block;
    if (!guest_space::copy_in(&block, address, sizeof block)) return {kEfault};
    if (block.fd != fd) return {kEbadf};
  }
  shm::Hold hold(g_lock);
  for (const Request& r : g_requests)
    if (!r.done && r.fd == fd && (!address || r.block == address)) return {0, kNotCanceled};
  return {0, kAllDone};
}

int64_t now() {
  return std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();
}

// aio_suspend(list, count, timeout): until one of the requests is complete.
Result suspend(uint64_t list, int32_t count, uint64_t timeout) {
  if (count < 1 || static_cast<size_t>(count) > kMaxRequests) return {kEinval};
  int64_t end = INT64_MAX;
  if (timeout) {
    int64_t time[2];
    if (!guest_space::copy_in(time, timeout, sizeof time)) return {kEfault};
    if (time[0] < 0 || time[1] < 0 || time[1] >= kSecond) return {kEinval};
    const int64_t start = now();
    if (time[0] < (INT64_MAX - start) / kSecond - 1) end = start + time[0] * kSecond + time[1];
  }
  std::vector<uint64_t> blocks(count);
  if (!guest_space::copy_in(blocks.data(), list, blocks.size() * sizeof(uint64_t))) return {kEfault};
  for (;;) {
    uint32_t seen;
    bool known = false;
    {
      shm::Hold hold(g_lock);
      for (const uint64_t block : blocks) {
        const Request* const r = block ? find(block) : nullptr;
        if (r && r->done) return {};
        known |= r != nullptr;
      }
      seen = g_completions.load();
    }
    if (!known) return {kEinval};
    const int64_t left = end == INT64_MAX ? -1 : end - now();
    if (end != INT64_MAX && left <= 0) return {kEagain};
    bool interrupted = false;
    shm::wait(&g_completions, seen, left, &interrupted);
    if (interrupted) return {kEintr};
  }
}

// lio_listio(mode, list, count, notification). Only the list as a whole notifies.
Result start_list(int32_t mode, uint64_t list, int32_t count, uint64_t notification) {
  constexpr int kNoWait = 1, kWait = 2, kNothing = 0, kRead = 1, kWrite = 2;
  if ((mode != kNoWait && mode != kWait) || count < 1 || count > kMaxListed) return {kEinval};
  Notification at_end{};
  if (mode == kNoWait && notification) {
    if (!guest_space::copy_in(&at_end, notification, sizeof at_end)) return {kEfault};
    if (const int error = check(at_end)) return {error};
  }
  uint64_t addresses[kMaxListed];
  Block blocks[kMaxListed];
  if (!guest_space::copy_in(addresses, list, count * sizeof(uint64_t))) return {kEfault};
  for (int i = 0; i < count; ++i) {
    if (!addresses[i]) continue;
    if (!guest_space::copy_in(&blocks[i], addresses[i], sizeof(Block))) return {kEfault};
    if (blocks[i].operation < kNothing || blocks[i].operation > kWrite) return {kEinval};
  }
  bool full = false, failed = false;
  for (int i = 0; i < count; ++i) {
    if (!addresses[i] || blocks[i].operation == kNothing) continue;
    int outcome = 0;
    const int error = submit(addresses[i], blocks[i], blocks[i].operation == kRead ? Kind::kRead : Kind::kWrite, &outcome);
    full |= error == kEagain;
    failed |= error || (mode == kWait && outcome);
  }
  notify(at_end);
  return {full ? kEagain : failed ? kEio : 0};
}

}  // namespace

bool call(int number, const uint64_t* a, Result* result) {
  switch (number) {
    case B_aio_read: *result = start(a[0], Kind::kRead); return true;
    case B_aio_write: *result = start(a[0], Kind::kWrite); return true;
    case B_aio_fsync: *result = sync(static_cast<uint32_t>(a[0]), a[1]); return true;
    case B_aio_error: *result = error_of(a[0]); return true;
    case B_aio_return: *result = take(a[0]); return true;
    case B_aio_cancel: *result = cancel(static_cast<int32_t>(a[0]), a[1]); return true;
    case B_aio_suspend: case B_aio_suspend_nocancel:
      *result = suspend(a[0], static_cast<int32_t>(a[1]), a[2]);
      return true;
    case B_lio_listio:
      *result = start_list(static_cast<int32_t>(a[0]), a[1], static_cast<int32_t>(a[2]), a[3]);
      return true;
    default: return false;
  }
}

void reset_after_fork() {
  new (&g_lock) shm::Lock;
  g_requests.clear();
}

}  // namespace idw::ikernel::async_files
