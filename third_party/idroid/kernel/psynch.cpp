// SPDX-License-Identifier: GPL-3.0-or-later

// libpthread's waits for its mutexes, condition variables and read-write locks. From iDroid's
// kernel/bsd.cpp, with the waiting done through ikernel/futex.h.
#include "psynch.h"

#include <atomic>
#include <cstdint>
#include <cstring>
#include <new>
#include <utility>

#include "commpage.h"
#include "gen/trap_names.inc"
#include "ikernel/futex.h"
#include "lock.h"
#include "log.h"
#include "threads.h"
#include "vm.h"

namespace idroid {
namespace {

using trap::Sys;
namespace futex = idw::ikernel::futex;
constexpr int kEintr = 4, kEnomem = 12, kEfault = 14, kEtimedout = 60;

// psynch condition variables (pthread condvars over non-ulock mutexes). The userspace
// side keeps the L/S/U sequence words; an ordinary signaller advances U before calling in. A
// waiter sleeps on U (a shared futex: process-shared condvars live in shared memory)
// for the value it saw, so a signal that came first is never lost, and returns EINTR:
// libpthread treats that as a wakeup and settles S itself (one waiter fewer).
uint32_t* cv_useq(uint64_t cv) {
  uint32_t bits;
  memcpy(&bits, reinterpret_cast<void*>(cv + 12), 4);
  bool misalign = (bits >> 29) & 1;
  return reinterpret_cast<uint32_t*>(cv + (misalign ? 24 : 32));
}

Sys psynch_mutexdrop(uint64_t m);

Sys psynch_cvwait(const uint64_t* a) {
  // (cv, cvlsgen, cvugen, mutex, mugen, flags, sec, nsec)
  if (!vm::writable(a[0], 48)) return Sys::fail(kEfault);
  const int64_t sec = static_cast<int64_t>(a[6]);
  const int32_t nsec = static_cast<int32_t>(a[7]);
  const int64_t limit = !sec && !nsec ? -1 : sec > INT64_MAX / 1000000000 - 1 ? INT64_MAX : sec * 1000000000 + nsec;
  // A mutex passed in had waiters when libpthread released it: the kernel hands it on
  // (XNU's mutexdrop) before the waiter sleeps.
  if (a[3]) psynch_mutexdrop(a[3]);
  threads::BlockingGuard bg;
  const auto result = futex::wait(reinterpret_cast<uint64_t>(cv_useq(a[0])), 4, static_cast<uint32_t>(a[2]), true, limit);
  return Sys::fail(result == futex::Result::kTimeout ? kEtimedout : kEintr);
}

Sys psynch_cvwake(uint64_t cv, bool all) {
  if (!vm::writable(cv, 48)) return Sys::fail(kEfault);
  futex::wake(reinterpret_cast<uint64_t>(cv_useq(cv)), true, all ? UINT32_MAX : 1);
  return Sys::ok(0);
}

Sys psynch_cvsignal(const uint64_t* a) {
  if (!a[3]) return psynch_cvwake(a[0], false);

  // We deliver directed signals as broadcasts. Unlike pthread_cond_broadcast,
  // pthread_cond_signal_thread_np does not advance U before entering the kernel.
  // Publish the signaller's L before waking: a waiter may have released its
  // mutex and sampled U without having slept yet.
  if (!vm::writable(a[0], 48)) return Sys::fail(kEfault);
  std::atomic_ref<uint32_t> u(*cv_useq(a[0]));
  uint32_t seen = static_cast<uint32_t>(a[2]);
  const uint32_t limit = static_cast<uint32_t>(a[1]) & ~0xffu;
  while (static_cast<int32_t>(limit - seen) > 0 && !u.compare_exchange_weak(seen, limit)) {}
  return psynch_cvwake(a[0], true);
}

// psynch mutexes (fairshare and firstfit policies, chosen per mutex). The userspace side
// keeps the sequence words; the kernel only parks lockers and hands the lock on. Here a
// mutex's handoffs are counted (a drop that comes before its waiter is not lost): a
// waiter takes one and returns, and libpthread then takes the lock or, if another
// thread got it first (firstfit), waits again.
struct MutexGrant {
  std::atomic<uint64_t> addr{0};
  std::atomic<uint32_t> grants{0};
};
constexpr int kMutexSlots = 4096;
MutexGrant g_mutex_grants[kMutexSlots];

MutexGrant* mutex_slot(uint64_t m) {
  uint32_t h = static_cast<uint32_t>((m >> 3) * 2654435761u) % kMutexSlots;
  for (int i = 0; i < kMutexSlots; ++i) {
    MutexGrant& g = g_mutex_grants[(h + i) % kMutexSlots];
    uint64_t cur = g.addr.load();
    if (cur == m) return &g;
    if (cur == 0) {
      uint64_t zero = 0;
      if (g.addr.compare_exchange_strong(zero, m) || zero == m) return &g;
    }
  }
  return nullptr;
}

Sys psynch_mutexwait(uint64_t m) {
  MutexGrant* g = mutex_slot(m);
  if (!g) return Sys::fail(kEnomem);
  while (true) {
    uint32_t v = g->grants.load();
    if (v > 0) {
      if (g->grants.compare_exchange_weak(v, v - 1)) return Sys::ok(0);
      continue;
    }
    threads::BlockingGuard bg;
    bool interrupted = false;
    shm::wait(&g->grants, 0, -1, &interrupted);
    if (interrupted) return Sys::fail(kEintr);
  }
}

Sys psynch_mutexdrop(uint64_t m) {
  MutexGrant* g = mutex_slot(m);
  if (!g) return Sys::fail(kEnomem);
  g->grants.fetch_add(1);
  shm::futex_wake_one(&g->grants);
  return Sys::ok(0);
}

// psynch read-write locks. libpthread keeps the lock's L/S/U sequence words and comes here
// only when a locker has to wait (psynch_rw_rdlock, psynch_rw_wrlock) or when the last
// holder leaves a lock that has waiters (psynch_rw_unlock: U has reached S and L carries
// K, E or W). What XNU's kern_synch.c does is done here: lockers queue by their sequence
// number; an unlock that finds all of them (L - U) queued grants the lowest, one writer or
// every reader below the lowest writer, and answers the bits libpthread folds into L and S;
// an unlock that came before its lockers is kept (a prepost) and granted by the locker
// that completes the count. After readers were granted with no writer behind them, a reader
// that still saw the K bit is let through at once (the overlap).
//
// A lock is known by its address in this process: one that processes share is not carried
// across them.
constexpr uint32_t kRwInc = 0x100, kRwCount = ~0xffu;
constexpr uint32_t kRwlK = 0x01, kRwlE = 0x02, kRwlW = 0x04, kRwlM = 0x40, kRwlI = 0x80;
constexpr uint32_t kRwsS = 0x01, kRwsSave = 0x04;

bool rw_lower(uint32_t x, uint32_t y) {
  x &= kRwCount, y &= kRwCount;
  return x < y ? (y - x) < (kRwCount / 2) : (x - y) > (kRwCount / 2);
}
bool rw_higher(uint32_t x, uint32_t y) {
  x &= kRwCount, y &= kRwCount;
  return x > y ? (x - y) < (kRwCount / 2) : (y - x) > (kRwCount / 2);
}
bool rw_same(uint32_t x, uint32_t y) { return (x & kRwCount) == (y & kRwCount); }

// How many lockers lie between two sequence words.
uint32_t rw_diff(uint32_t upto, uint32_t lowest) {
  upto &= kRwCount, lowest &= kRwCount;
  if (upto == lowest) return 0;
  if (rw_lower(upto, lowest)) std::swap(upto, lowest);
  uint32_t d = upto > lowest ? upto - lowest : (kRwCount - lowest) + upto + kRwInc;
  return d >> 8;
}

struct RwWaiter {
  RwWaiter* next = nullptr;
  uint32_t seq = 0;
  uint32_t bits = 0;  // what its call answers
  std::atomic<uint32_t> granted{0};
};

struct RwQueue {
  uint64_t addr = 0;
  RwWaiter* first[2] = {nullptr, nullptr};  // readers, writers: by sequence number
  uint32_t count[2] = {0, 0};
  bool init_cleared = false;   // the lock was seen reset (I bit) and what was kept is dropped
  bool overlap_guard = false;  // readers were granted and no writer waits
  uint32_t next_seq = kRwsS, last_seq = kRwsS, last_unlock_seq = kRwlI;
  uint32_t prepost_count = 0, prepost_lseq = 0, prepost_sseq = kRwsS;
  int64_t used_at = 0;  // seconds

  bool in_use() const { return count[0] || count[1] || prepost_count; }
  void clear() {
    next_seq = kRwsS, overlap_guard = false;
    prepost_count = 0, prepost_lseq = 0, prepost_sseq = kRwsS;
    last_unlock_seq = kRwlI, last_seq = kRwsS;
  }
};
constexpr int kRwQueues = 512;
constexpr int64_t kRwIdleSeconds = 10;  // XNU frees a queue nobody used for this long
RwQueue g_rw_queues[kRwQueues];
Lock g_rw_lock;

void rw_table_lock() { g_rw_lock.lock(); }
void rw_table_unlock() { g_rw_lock.unlock(); }

// The lock's queue, made if it has none. Null when every queue has waiters.
RwQueue* rw_queue(uint64_t addr) {
  const int64_t now = static_cast<int64_t>(commpage::absolute_time() / commpage::kFrequency);
  RwQueue* spare = nullptr;
  for (auto& q : g_rw_queues) {
    if (q.addr == addr) {
      // Left alone this long, it is the kernel's freed one: the lock starts over.
      if (!q.in_use() && now - q.used_at >= kRwIdleSeconds) {
        q.clear();
        q.init_cleared = false;
      }
      q.used_at = now;
      return &q;
    }
    if (q.in_use()) continue;
    // One never used, or else the one left alone the longest.
    if (!spare || (spare->addr && (!q.addr || q.used_at < spare->used_at))) spare = &q;
  }
  if (!spare) return nullptr;
  spare->clear();
  spare->init_cleared = false;
  spare->addr = addr;
  spare->used_at = now;
  return spare;
}

void rw_enqueue(RwQueue& q, int kind, RwWaiter* w) {
  RwWaiter** at = &q.first[kind];
  while (*at && !rw_higher((*at)->seq, w->seq)) at = &(*at)->next;
  w->next = *at;
  *at = w;
  ++q.count[kind];
}

// The first waiter of a kind leaves with `bits`.
void rw_wake_first(RwQueue& q, int kind, uint32_t bits) {
  RwWaiter* w = q.first[kind];
  q.first[kind] = w->next;
  --q.count[kind];
  w->bits = bits;
  w->granted.store(1, std::memory_order_release);
  shm::futex_wake_one(&w->granted);
}

// Waiters of a kind up to a sequence number.
uint32_t rw_count_to(const RwQueue& q, int kind, uint32_t upto) {
  if (!q.count[kind] || rw_higher(q.first[kind]->seq, upto)) return 0;
  uint32_t n = 0;
  for (RwWaiter* w = q.first[kind]; w; w = w->next) {
    if (rw_higher(w->seq, upto)) break;
    ++n;
    if (rw_same(w->seq, upto)) break;
  }
  return n;
}

// The lock was reset in userspace (I bit): the first call to notice drops what was kept.
bool rw_check_init(RwQueue& q, uint32_t lgen) {
  if (!(lgen & kRwlI)) return false;
  if (!q.init_cleared) {
    q.clear();
    q.init_cleared = true;
  }
  return true;
}

// An unlock's grants (XNU: kwq_handle_unlock). `self` is -1 for an unlock; for a locker
// that completes a prepost it is its kind (0 reader, 1 writer) and `self_seq` its sequence
// number, and `self_granted` says whether it is among those granted. The update bits.
uint32_t rw_grant(RwQueue& q, uint32_t rw_wc, int self, uint32_t self_seq, bool* self_granted) {
  q.last_seq = rw_wc;
  q.last_unlock_seq = rw_wc & kRwCount;
  q.overlap_guard = false;
  if (self_granted) *self_granted = false;

  bool present[2];
  uint32_t low[2] = {0, 0};
  for (int k = 0; k < 2; ++k) {
    present[k] = q.count[k] || self == k;
    if (!present[k]) continue;
    low[k] = q.count[k] ? q.first[k]->seq : self_seq;
    if (q.count[k] && self == k && rw_lower(self_seq, low[k])) low[k] = self_seq;
  }
  if (!present[0] && !present[1]) return 0;

  uint32_t bits = 0;
  if (present[0] && !(present[1] && rw_lower(low[1], low[0]))) {
    // Readers: all of them, or those below the lowest writer.
    uint32_t n;
    bool mine = false;
    if (present[1]) {
      bits |= kRwlW | kRwlK;
      n = rw_count_to(q, 0, low[1]);
      mine = self == 0 && rw_lower(self_seq, low[1]);
    } else {
      q.overlap_guard = true;
      n = q.count[0];
      mine = self == 0;
    }
    if (mine) ++n;
    bits += n << 8;
    q.next_seq = (rw_wc & kRwCount) + bits;
    if (mine && self_granted) *self_granted = true;
    while (q.count[0] && (!present[1] || rw_lower(q.first[0]->seq, low[1]))) rw_wake_first(q, 0, bits);
  } else {
    // One writer.
    bits = kRwInc | kRwlK | kRwlE;
    if (self == 1 && low[1] == (self_seq & kRwCount)) {
      if (q.count[1]) bits |= kRwlW;
      if (self_granted) *self_granted = true;
    } else {
      if (q.count[1] > 1 || self == 1) bits |= kRwlW;
      rw_wake_first(q, 1, bits);
    }
    q.next_seq = (rw_wc & kRwCount) + bits;
  }
  return bits;
}

Sys psynch_rw_lock(int kind, const uint64_t* a) {
  // (rwlock, lgenval, ugenval, rw_wc, flags)
  uint32_t lgen = static_cast<uint32_t>(a[1]), rw_wc = static_cast<uint32_t>(a[3]);
  uint32_t seq = lgen & kRwCount;
  RwWaiter self;
  self.seq = seq;

  rw_table_lock();
  RwQueue* q = rw_queue(a[0]);
  if (!q) {
    rw_table_unlock();
    logf("psynch rwlock %#llx: every queue is in use", static_cast<unsigned long long>(a[0]));
    return Sys::fail(kEnomem);
  }
  rw_check_init(*q, lgen);

  // A reader after readers were granted with no writer behind them: through at once.
  if (kind == 0 && q->overlap_guard && !(rw_wc & kRwsSave) && !(lgen & kRwlW) &&
      (rw_lower(rw_wc, q->next_seq) || rw_same(rw_wc, q->next_seq) ||
       rw_higher(q->last_seq, rw_wc) || rw_same(q->last_seq, rw_wc))) {
    q->next_seq += kRwInc;
    uint32_t bits = kRwInc | (q->next_seq & 0xff) | kRwlM;
    rw_table_unlock();
    return Sys::ok(bits);
  }

  // An unlock came before its lockers: the one that completes their count grants.
  if (q->prepost_count && (rw_lower(seq, q->prepost_lseq) || rw_same(seq, q->prepost_lseq))) {
    if (--q->prepost_count == 0) {
      uint32_t sseq = q->prepost_sseq;
      q->prepost_lseq = 0, q->prepost_sseq = kRwsS;
      q->init_cleared = false;
      bool mine = false;
      uint32_t bits = rw_grant(*q, sseq, kind, seq, &mine);
      if (mine) {
        rw_table_unlock();
        return Sys::ok(bits);
      }
    }
  }

  rw_enqueue(*q, kind, &self);
  rw_table_unlock();
  while (!self.granted.load(std::memory_order_acquire)) {
    bool interrupted = false;
    {
      threads::BlockingGuard bg;
      shm::wait(&self.granted, 0, -1, &interrupted);
    }
    if (!interrupted) continue;
    // The queue holds our stack address until grant or removal.
    Hold hold(g_rw_lock);
    for (RwWaiter** link = &q->first[kind]; *link; link = &(*link)->next) {
      if (*link != &self) continue;
      *link = self.next;
      --q->count[kind];
      return Sys::fail(kEintr);
    }
  }
  return Sys::ok(self.bits);
}

Sys psynch_rw_unlock(const uint64_t* a) {
  // (rwlock, lgenval, ugenval, rw_wc, flags)
  uint32_t lgen = static_cast<uint32_t>(a[1]), ugen = static_cast<uint32_t>(a[2]);
  uint32_t rw_wc = static_cast<uint32_t>(a[3]);
  uint32_t seq = lgen & kRwCount;

  rw_table_lock();
  RwQueue* q = rw_queue(a[0]);
  if (!q) {
    rw_table_unlock();
    logf("psynch rwlock %#llx: every queue is in use", static_cast<unsigned long long>(a[0]));
    return Sys::fail(kEnomem);
  }
  bool init = rw_check_init(*q, lgen);
  uint32_t bits = 0;
  // Older than the last unlock handled: a spurious one.
  if (q->last_unlock_seq == kRwlI || !rw_lower(ugen, q->last_unlock_seq)) {
    uint32_t want = rw_diff(lgen, ugen);
    uint32_t have = rw_count_to(*q, 0, seq);
    if (have < want) have += rw_count_to(*q, 1, seq);
    if (have == 0 || have < want) {
      // Lockers still on their way in: kept for them.
      if ((q->prepost_sseq & kRwsS) || rw_higher(rw_wc, q->prepost_sseq) || rw_same(rw_wc, q->prepost_sseq)) {
        q->prepost_count = want - have;
        q->prepost_lseq = seq;
        q->prepost_sseq = rw_wc;
        bits = lgen;
      }
    } else {
      if (init) q->init_cleared = false;
      q->prepost_count = 0, q->prepost_lseq = 0, q->prepost_sseq = kRwsS;
      bits = rw_grant(*q, rw_wc, -1, 0, nullptr);
    }
  }
  rw_table_unlock();
  return Sys::ok(bits);
}

}  // namespace

bool psynch::call(int number, const uint64_t* a, Sys* out) {
  using namespace gen;
  switch (number) {
    case B_psynch_mutexwait: *out = psynch_mutexwait(a[0]); return true;
    case B_psynch_mutexdrop: *out = psynch_mutexdrop(a[0]); return true;
    case B_psynch_cvwait: *out = psynch_cvwait(a); return true;
    case B_psynch_cvsignal: *out = psynch_cvsignal(a); return true;
    case B_psynch_cvbroad: *out = psynch_cvwake(a[0], true); return true;
    case B_psynch_cvclrprepost: *out = Sys::ok(0); return true;
    case B_psynch_rw_rdlock: *out = psynch_rw_lock(0, a); return true;
    case B_psynch_rw_wrlock: *out = psynch_rw_lock(1, a); return true;
    case B_psynch_rw_unlock: *out = psynch_rw_unlock(a); return true;
    default: return false;
  }
}

void psynch::reset_after_fork() {
  new (&g_rw_lock) Lock();
  for (RwQueue& q : g_rw_queues) q = {};
  for (MutexGrant& g : g_mutex_grants) g.grants.store(0);
}

}  // namespace idroid
