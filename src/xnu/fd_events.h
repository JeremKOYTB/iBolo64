// SPDX-License-Identifier: GPL-3.0-or-later

// What kqueues, poll() and select() need to know of a descriptor.
#pragma once
#include <atomic>
#include <cstdint>

namespace idroid::fd_events {

// EVFILT_SOCK's flags
inline constexpr uint32_t kReadClosed = 0x2, kWriteClosed = 0x4, kConnected = 0x800, kDisconnected = 0x1000;

struct State {
  bool readable = false, writable = false;
  bool read_end = false, write_end = false;  // nothing more will come, nobody will read
  int64_t read_bytes = 0, write_room = 0;
  // Count what arrived and what was taken away, from 1 on.
  uint64_t read_changes = 1, write_changes = 1;
  uint32_t socket = 0;  // EVFILT_SOCK's flags that hold
};

// Called once, in the first process, after shm::init().
void init();

bool state(int fd, State* out);  // false: not open

// Moves when a watched descriptor may have changed. A word of this process alone.
std::atomic<uint32_t>* changes();
void changed();
void changed(int task);  // of another process, by its index in the IPC layer
// False when the file cannot tell of changes: look at its state every now and then.
bool watch(int fd);

// kqueues as descriptors
int queue_of(int fd);         // -1: not one
int install_queue(int queue);  // its descriptor, -1: no room
void queue_changed();          // some kqueue has become ready
void close_queues();           // a cloned process has none of its parent's

}  // namespace idroid::fd_events
