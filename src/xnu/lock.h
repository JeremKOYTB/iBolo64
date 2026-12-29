// SPDX-License-Identifier: GPL-3.0-or-later

// Locks and waits of this process alone, as iDroid's kernel/lock.h offers them.
#pragma once
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <ctime>
#include <mutex>

#include "shm.h"

namespace idroid {

// A thread that waits for one can be stopped for a fork, which SRW locks do not allow.
using Lock = shm::Lock;
using Hold = shm::Hold;

// In place of std::mutex and std::condition_variable, for the same reason.
class Mutex {
 public:
  void lock() { lock_.lock(); }
  void unlock() { lock_.unlock(); }

  bool try_lock() { return lock_.try_lock(); }

 private:
  Lock lock_;
};
class Condition {
 public:
  void notify_one() { notify_all(); }
  void notify_all() {
    changes_.fetch_add(1);
    shm::futex_wake_all(&changes_);
  }
  void wait(std::unique_lock<Mutex>& hold) { wait_ns(hold, -1); }
  template <typename Done>
  void wait(std::unique_lock<Mutex>& hold, Done done) {
    while (!done()) wait(hold);
  }
  std::cv_status wait_for(std::unique_lock<Mutex>& hold, std::chrono::nanoseconds time) {
    return wait_ns(hold, time.count()) ? std::cv_status::no_timeout : std::cv_status::timeout;
  }

 private:
  bool wait_ns(std::unique_lock<Mutex>& hold, int64_t ns) {
    const uint32_t seen = changes_.load();
    hold.unlock();
    const bool woken = shm::wait(&changes_, seen, ns);
    hold.lock();
    return woken;
  }
  std::atomic<uint32_t> changes_{0};
};

inline void futex_private_wait(std::atomic<uint32_t>* word, uint32_t value, const struct timespec* timeout) {
  shm::wait(word, value, timeout ? static_cast<int64_t>(timeout->tv_sec) * 1000000000 + timeout->tv_nsec : -1);
}
inline void futex_private_wake(std::atomic<uint32_t>* word) { shm::futex_wake_one(word); }

enum : int { FUTEX_WAIT_PRIVATE, FUTEX_WAKE_PRIVATE };
template <typename T>
void futex_call(std::atomic<T>* word, int operation, int value, const struct timespec* timeout = nullptr) {
  static_assert(sizeof(*word) == 4);
  auto* const w = reinterpret_cast<std::atomic<uint32_t>*>(word);
  if (operation == FUTEX_WAIT_PRIVATE) futex_private_wait(w, static_cast<uint32_t>(value), timeout);
  else if (value == 1) shm::futex_wake_one(w);
  else shm::futex_wake_all(w);
}

// Zero-filled memory of this process that is backed as it is used.
void* private_table(size_t size);
void clear_private_table(void* table, size_t size);

}  // namespace idroid
