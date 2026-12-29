// SPDX-License-Identifier: GPL-3.0-or-later

#include "ikernel/poll.h"

#include <algorithm>
#include <vector>

#include "ikernel/commpage.h"
#include "ikernel/file_table.h"
#include "kernel/gen/trap_names.inc"
#include "vm/guest_space.h"
#include "xnu/fd_events.h"
#include "xnu/shm.h"
#include "xnu/signals.h"
#include "xnu/threads.h"

namespace idw::ikernel::poll {
namespace {

using namespace idroid::gen;
using files::Result;
namespace events = idroid::fd_events;
namespace space = guest_space;

constexpr int kEintr = 4, kEbadf = 9, kEfault = 14, kEinval = 22;

// Looks with `check`, which gives the number of ready descriptors, until there are some or the
// time is over. `limit` in ns, negative: none.
template <typename F>
Result wait_for(const std::vector<int32_t>& fds, int64_t limit, F check) {
  constexpr int64_t kLook = 10000000;  // for files that do not tell of changes
  const uint64_t start = commpage::absolute_time();
  std::atomic<uint32_t>* const word = events::changes();
  bool silent = false;
  if (limit)
    for (const int32_t fd : fds) silent |= !events::watch(fd);
  for (;;) {
    const uint32_t seen = word->load();
    const uint64_t ready = check();
    if (ready || !limit) return {0, ready};
    int64_t left = -1;
    if (limit > 0) {
      left = limit - static_cast<int64_t>((commpage::absolute_time() - start) * 125 / 3);
      if (left <= 0) return {};
    }
    if (silent) left = left < 0 ? kLook : std::min(left, kLook);
    idroid::threads::BlockingGuard blocking;
    bool interrupted = false;
    idroid::shm::wait(word, seen, left, &interrupted);
    if (interrupted && word->load() == seen) return {kEintr};
  }
}

// poll(list, count, milliseconds)
Result poll(const uint64_t* a) {
  enum : int16_t { kIn = 1, kOut = 4, kHangUp = 0x10, kInvalid = 0x20, kNormal = 0x40 };
  struct Entry {
    int32_t fd;
    int16_t wanted, ready;
  };
  const auto count = static_cast<uint32_t>(a[1]);
  if (count > static_cast<uint32_t>(files::kMaxFiles)) return {kEinval};
  std::vector<Entry> list(count);
  if (count && !space::copy_in(list.data(), a[0], count * sizeof(Entry))) return {kEfault};
  std::vector<int32_t> fds;
  for (const Entry& e : list)
    if (e.fd >= 0) fds.push_back(e.fd);
  const auto milliseconds = static_cast<int32_t>(a[2]);
  const Result r = wait_for(fds, milliseconds < 0 ? -1 : milliseconds * 1000000LL, [&] {
    uint64_t ready = 0;
    for (Entry& e : list) {
      e.ready = 0;
      events::State s;
      if (e.fd < 0) continue;
      if (!events::state(e.fd, &s)) {
        e.ready = kInvalid;
      } else {
        if (s.readable || s.read_end) e.ready |= e.wanted & (kIn | kNormal);
        if (s.read_end && s.write_end) e.ready |= kHangUp;
        else if (s.writable) e.ready |= e.wanted & kOut;
      }
      ready += e.ready != 0;
    }
    return ready;
  });
  if (r.error) return r;
  return count && !space::copy_out(a[0], list.data(), count * sizeof(Entry)) ? Result{kEfault} : r;
}

// select(count, read, write, except, time)
Result select(const uint64_t* a, int64_t limit) {
  const auto count = static_cast<int32_t>(a[0]);
  if (count < 0) return {kEinval};
  const size_t bits = static_cast<size_t>(std::min(count, files::kMaxFiles)), words = (bits + 31) / 32;
  std::vector<uint32_t> wanted[3], ready[3];
  std::vector<int32_t> fds;
  for (int set = 0; set < 3; ++set) {
    wanted[set].resize(words);
    if (a[1 + set] && words && !space::copy_in(wanted[set].data(), a[1 + set], words * 4)) return {kEfault};
  }
  for (size_t fd = 0; fd < bits; ++fd) {
    if (!((wanted[0][fd / 32] | wanted[1][fd / 32] | wanted[2][fd / 32]) >> fd % 32 & 1)) continue;
    if (!files::file_of(fd)) return {kEbadf};
    fds.push_back(static_cast<int32_t>(fd));
  }
  const Result r = wait_for(fds, limit, [&] {
    uint64_t n = 0;
    for (auto& set : ready) set.assign(words, 0);
    for (const int32_t fd : fds) {
      const size_t word = static_cast<size_t>(fd) / 32;
      const uint32_t bit = 1u << fd % 32;
      events::State s;
      if (!events::state(fd, &s)) continue;
      if ((wanted[0][word] & bit) && (s.readable || s.read_end)) ready[0][word] |= bit, ++n;
      if ((wanted[1][word] & bit) && s.writable) ready[1][word] |= bit, ++n;
    }
    return n;
  });
  if (r.error) return r;
  for (int set = 0; set < 3; ++set)
    if (a[1 + set] && words && !space::copy_out(a[1 + set], ready[set].data(), words * 4)) return {kEfault};
  return r;
}

// `unit`: ns in the second field, which is as wide as the first for a timespec.
int read_time(uint64_t at, int64_t unit, int64_t* limit) {
  int64_t time[2];
  *limit = -1;
  if (!at) return 0;
  if (!space::copy_in(time, at, sizeof time)) return kEfault;
  if (unit != 1) time[1] = static_cast<int32_t>(time[1]);
  if (time[0] < 0 || time[1] < 0 || time[1] * unit >= 1000000000) return kEinval;
  *limit = std::min<int64_t>(time[0], 1000000000) * 1000000000 + time[1] * unit;
  return 0;
}

}  // namespace

bool call(int number, const uint64_t* a, Result* result) {
  int64_t limit;
  switch (number) {
    case B_poll: case B_poll_nocancel: *result = poll(a); return true;
    case B_select: case B_select_nocancel: {
      const int error = read_time(a[4], 1000, &limit);
      *result = error ? Result{error} : select(a, limit);
      return true;
    }
    case B_pselect: case B_pselect_nocancel: {
      if (const int error = read_time(a[4], 1, &limit)) {
        *result = {error};
        return true;
      }
      // Another signal mask while it waits. A handler that ends the wait still runs under it.
      idroid::ThreadHost* const th = idroid::self_thread();
      const uint32_t before = th->signal_mask;
      uint32_t mask;
      if (a[5] && !space::copy_in(&mask, a[5], sizeof mask)) {
        *result = {kEfault};
        return true;
      }
      if (a[5]) th->signal_mask = mask & ~idroid::kUnblockable;
      *result = select(a, limit);
      if (a[5] && result->error == kEintr) {
        th->has_saved_mask = true;
        th->saved_mask = before;
      } else {
        th->signal_mask = before;
      }
      return true;
    }
    default: return false;
  }
}

}  // namespace idw::ikernel::poll
