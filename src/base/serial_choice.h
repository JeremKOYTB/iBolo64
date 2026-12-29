// SPDX-License-Identifier: GPL-3.0-or-later

// The serial number that iOS shows: the one of the registry, unless the file "serial" beside the
// root holds another. The rules are iDroid's (Kernel.java).
#pragma once
#include <algorithm>
#include <string>

#include "base/beside_root.h"

namespace idw::serial_choice {

inline constexpr wchar_t kFile[] = L"serial";
inline constexpr char kDefault[] = "F2LXJ0NN0D27";
inline constexpr size_t kLongest = 32;

inline bool valid(const std::string& s) {
  return !s.empty() && s.size() <= kLongest && std::all_of(s.begin(), s.end(), [](char c) {
    return (c >= '0' && c <= '9') || (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z');
  });
}
// Empty: the default.
inline std::string read(const std::wstring& root) {
  const std::string s = beside_root::read(root, kFile);
  return valid(s) ? s : "";
}

}  // namespace idw::serial_choice
