// SPDX-License-Identifier: GPL-3.0-or-later

// The kernel's memory that all guest processes share, at one address in each. The interface
// is iDroid's kernel/shm.h; the memory is a sparse Windows section, and waiting goes through
// ikernel/futex.h.
#pragma once
#include <atomic>
#include <cstddef>
#include <cstdint>

namespace idroid::shm {

// Makes the memory and gives its section, inheritable, or maps the one that `*section` names.
// After futex::init(). False when out of memory.
bool init(void** section);

void* alloc(size_t size);      // zero-filled
void* alloc_raw(size_t size);  // not cleared
void free(void* p);
template <typename T>
T* make(size_t count = 1) { return static_cast<T*>(alloc(sizeof(T) * count)); }

// Address space for a table too large to back with memory at once; never freed. A part of it
// is zero-filled memory from its first commit() on.
void* reserve(size_t size);
void commit(void* p, size_t size);

// The tables of the kernel's parts. Every process asks for them in the same order: the first one
// makes them, the others get the same ones. True when it is new.
bool next_root(void** p, size_t size, bool reserved);
template <typename T>
bool root(T*& p, size_t count = 1) { return next_root(reinterpret_cast<void**>(&p), sizeof(T) * count, false); }
template <typename T>
bool reserved_root(T*& p, size_t count) { return next_root(reinterpret_cast<void**>(&p), sizeof(T) * count, true); }

// A lock between threads of all processes. It outlives a holder that dies: the next one
// takes it over.
class Lock {
 public:
  void lock();
  bool try_lock();
  void unlock();

 private:
  std::atomic<uint32_t> s_{0};  // the holder's thread id, bit 0: somebody sleeps
};

struct Hold {
  explicit Hold(Lock& l) : l_(l) { l_.lock(); }
  ~Hold() { l_.unlock(); }
  Hold(const Hold&) = delete;
  Hold& operator=(const Hold&) = delete;
  Lock& l_;
};

// fork() stops the world by itself (base/world.h).
struct QuiesceGuard {
  QuiesceGuard() {}
  ~QuiesceGuard() {}
};

void futex_wake_one(std::atomic<uint32_t>* word);
void futex_wake_all(std::atomic<uint32_t>* word);
// Sleeps while *word == expect; timeout_ns < 0: no limit. False on timeout. Signals end only a
// wait that has `interrupted` to say so.
bool wait(std::atomic<uint32_t>* word, uint32_t expect, int64_t timeout_ns, bool* interrupted = nullptr);

enum class SpinSite : uint32_t { kMachRcv = 1, kWorker = 2 };
inline bool spin_for_change(SpinSite, uint32_t, std::atomic<uint32_t>*, uint32_t, int64_t*) { return false; }

}  // namespace idroid::shm
