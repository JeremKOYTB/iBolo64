// SPDX-License-Identifier: GPL-3.0-or-later

// Waiting on a guest address, within a process and across processes. WaitOnAddress works
// in one process only, and a cloned process would inherit its record of waiters.
#pragma once
#include <atomic>
#include <cstdint>

namespace idw::ikernel::futex {

enum class Result { kWoken, kChanged, kTimeout, kFault, kNoSlot, kInterrupted };

// After shared_arena::init(). `first`: in the session's first process, which makes the table.
bool init(bool first);

// Sleeps while the `size` (4 or 8) bytes at `address` equal `expected`. With `shared`,
// waiters are found from every process that maps the memory. timeout_ns < 0: no limit.
// `*remaining`, when given, gets the number of waiters left on the address.
Result wait(uint64_t address, unsigned size, uint64_t expected, bool shared, int64_t timeout_ns,
            uint32_t* remaining = nullptr);

// Wakes up to `count` waiters, first come first served. Returns how many.
uint32_t wake(uint64_t address, bool shared, uint32_t count);

// The same for a word of the kernel's, in memory at one address in every process or, below that,
// in this process alone.
// Only an interruptible one ends with kInterrupted, as waits on guest addresses do.
Result wait_word(const std::atomic<uint32_t>* word, uint32_t expected, int64_t timeout_ns, bool interruptible = false);
uint32_t wake_word(const std::atomic<uint32_t>* word, uint32_t count);

// Interruptions: `check` tells whether the calling thread has something better to do than sleep.
// Whoever changes its answer then calls interrupt() with that thread's place(). It can also
// make another wait of the thread return early, as if woken.
void set_interrupt_check(bool (*check)());
uint32_t place();
void interrupt(uint32_t place);

void sleep(int64_t ns);

// The calling thread ends.
void thread_exit();
// In a cloned process: the thread's waiting place is the parent's.
void after_fork_child();
// Drops the waiters of a process that has ended or is about to.
void forget_process(uint32_t pid);

}  // namespace idw::ikernel::futex
