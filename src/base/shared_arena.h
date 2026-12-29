// SPDX-License-Identifier: GPL-3.0-or-later

// Memory that every guest process of one ikernel session shares, at one address.
#pragma once
#include <windows.h>

#include <atomic>
#include <cstddef>
#include <cstdint>

namespace idw::shared_arena {

// Makes the memory and gives its section, inheritable, or maps the one that `*section` names.
// Before any other use.
bool init(HANDLE* section);

// The whole of it, for its only user, zero-filled at first.
inline constexpr size_t kSize = 16 * 1024 * 1024;
void* memory();

// Unique across the session.
uint64_t next_id();

// A lock in shared memory. It outlives a holder that dies: the next one takes it over, so
// what it protects must stay readable after every single store.
class Lock {
 public:
  void lock();
  void unlock();

 private:
  std::atomic<uint32_t> owner_{0};  // process id
};

struct Hold {
  explicit Hold(Lock& l) : lock(l) { lock.lock(); }
  ~Hold() { lock.unlock(); }
  Hold(const Hold&) = delete;
  Hold& operator=(const Hold&) = delete;
  Lock& lock;
};

}  // namespace idw::shared_arena
