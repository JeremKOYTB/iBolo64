// SPDX-License-Identifier: GPL-3.0-or-later

// IOKit services of installed packages: there are none.
#pragma once
#include <cstdint>
#include <string>
#include <vector>

namespace idroid::iokit_package {

inline constexpr int32_t kNotAttached = static_cast<int32_t>(0xE00002D9);  // kIOReturnNotAttached
inline constexpr uint32_t kMethod = 2, kMaxBytes = 1u << 20;

inline int open(const char*, const std::string&, uint32_t, uint32_t, int32_t* result) {
  *result = kNotAttached;
  return -1;
}
inline void close(int) {}
template <typename... Rest>
int32_t exchange(int, uint32_t, Rest&&...) {
  return kNotAttached;
}

}  // namespace idroid::iokit_package
