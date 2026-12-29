// SPDX-License-Identifier: GPL-3.0-or-later

#include "base/world.h"

#include <windows.h>

#include <atomic>
#include <cstdint>
#include <vector>

namespace idw::world {
namespace {

std::atomic<int> g_active{1};
std::atomic<bool> g_stopped{false};
// Set while the world runs. A kernel object of this process alone: a waiter leaves no
// record in memory that a clone would inherit.
HANDLE g_running;

// Threads that have left g_active but still run the C library's and Windows' exit code.
SRWLOCK g_exiting_lock = SRWLOCK_INIT;
std::vector<HANDLE> g_exiting;

// The thread that has stopped the others may still sleep for short.
thread_local bool t_stopper = false;

void enter() {
  for (;;) {
    g_active.fetch_add(1);
    if (!g_stopped.load() || t_stopper) return;
    g_active.fetch_sub(1);
    WaitForSingleObject(g_running, INFINITE);
  }
}
void leave() { g_active.fetch_sub(1); }

void close_exited(DWORD timeout) {
  std::erase_if(g_exiting, [timeout](HANDLE thread) {
    if (WaitForSingleObject(thread, timeout) != WAIT_OBJECT_0) return false;
    CloseHandle(thread);
    return true;
  });
}

}  // namespace

bool init() {
  g_running = CreateEventW(nullptr, TRUE, TRUE, nullptr);
  return g_running != nullptr;
}

void thread_starting() { g_active.fetch_add(1); }
void thread_not_started() { leave(); }

void thread_exiting() {
  HANDLE self = nullptr;
  if (!DuplicateHandle(GetCurrentProcess(), GetCurrentThread(), GetCurrentProcess(), &self, SYNCHRONIZE, FALSE, 0))
    __fastfail(FAST_FAIL_FATAL_APP_EXIT);
  AcquireSRWLockExclusive(&g_exiting_lock);
  close_exited(0);
  g_exiting.push_back(self);
  ReleaseSRWLockExclusive(&g_exiting_lock);
  leave();
}

void safepoint() {
  if (!g_stopped.load()) return;
  leave();
  enter();
}

Blocking::Blocking() { leave(); }
Blocking::~Blocking() { enter(); }

namespace {
void stop(const std::function<void()>& interrupt, uint64_t limit_ms) {
  while (g_stopped.exchange(true)) safepoint();
  t_stopper = true;
  ResetEvent(g_running);
  interrupt();
  const uint64_t end = GetTickCount64() + limit_ms;
  for (unsigned spins = 0; g_active.load() != 1; ++spins) {
    if (spins < 1000) YieldProcessor();
    else if (limit_ms && GetTickCount64() > end) return;
    else Sleep(spins < 2000 ? 0 : 1);
  }
}
}  // namespace

void stop_for_exit(const std::function<void()>& interrupt) { stop(interrupt, 2000); }

bool stop_and_clone(const std::function<void()>& interrupt, const std::function<bool()>& clone) {
  stop(interrupt, 0);
  close_exited(INFINITE);

  const bool child = clone();
  if (child) {
    g_active = 1;
    if (!init()) __fastfail(FAST_FAIL_FATAL_APP_EXIT);
  }
  t_stopper = false;
  g_stopped.store(false);
  SetEvent(g_running);
  return child;
}

}  // namespace idw::world
