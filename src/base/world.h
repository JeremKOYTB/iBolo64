// SPDX-License-Identifier: GPL-3.0-or-later

// Stops every other thread at a point where it holds no lock, so that the process can be
// cloned. A clone has only the calling thread: a lock another thread held, the Windows
// heap's among them, would stay locked in it for good.
//
// A thread is active while it may hold a lock. It is not while it sleeps in a Blocking
// section or waits in safepoint().
#pragma once
#include <functional>

namespace idw::world {

// Called once, by the first thread, which is active from then on.
bool init();

// Counts a thread about to be created as active already; undo when creation fails.
void thread_starting();
void thread_not_started();
// The calling thread is done and only has to return from its start function.
void thread_exiting();

// Waits here while another thread has the world stopped.
void safepoint();

// Around a host wait that may take long. No lock may be held, and nothing but the wait
// may happen inside.
struct Blocking {
  Blocking();
  ~Blocking();
  Blocking(const Blocking&) = delete;
  Blocking& operator=(const Blocking&) = delete;
};

// Stops the world and runs `clone`, which returns true in the cloned process. `interrupt`
// must make every thread in guest code reach safepoint() soon.
bool stop_and_clone(const std::function<void()>& interrupt, const std::function<bool()>& clone);

// Stops the world for good: the process is about to end. Gives up on threads that do not stop
// within a while.
void stop_for_exit(const std::function<void()>& interrupt);

}  // namespace idw::world
