// SPDX-License-Identifier: GPL-3.0-or-later

// How much memory a system believes it has: the phone's, unless the file "memory" beside its root
// holds another number of GB. ikernel reads it when the system starts.
#pragma once
#include <cstdlib>
#include <string>

#include "base/beside_root.h"

namespace idw::memory_choice {

inline constexpr unsigned kOfThePhone = 6, kLeast = 4, kMost = 16;  // GB
inline constexpr wchar_t kFile[] = L"memory";

inline unsigned read(const std::wstring& root) {
  const unsigned long value = strtoul(beside_root::read(root, kFile).c_str(), nullptr, 10);
  return value >= kLeast && value <= kMost ? static_cast<unsigned>(value) : kOfThePhone;
}
inline bool write(const std::wstring& root, unsigned value) {
  return value >= kLeast && value <= kMost && beside_root::write(root, kFile, std::to_string(value));
}

}  // namespace idw::memory_choice
