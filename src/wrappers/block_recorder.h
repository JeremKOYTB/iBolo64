// SPDX-License-Identifier: GPL-3.0-or-later

// Writes down which translations a program runs, in order, for "ibolo64 order".
#pragma once
#include <atomic>
#include <cstdint>

namespace idw::block_recorder {

inline const std::atomic<uint32_t>* g_wanted;  // null unless this session records
void begin();

// From now on, when `wanted` becomes other than 0, this process forgets the shared translations, so that
// every one it needs passes by, and writes PID.blocks in the directory: `guest_code`, then their locations.
void prepare(const wchar_t* directory, uint64_t guest_code, const std::atomic<uint32_t>* wanted);

// At each system call.
inline void look() {
  if (g_wanted && g_wanted->load(std::memory_order_relaxed)) [[unlikely]] begin();
}

}  // namespace idw::block_recorder
