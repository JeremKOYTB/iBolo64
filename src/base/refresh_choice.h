// SPDX-License-Identifier: GPL-3.0-or-later

// How often a second iOS draws at most: as the phone does, unless the file "refresh" beside the
// root holds another of the rates. ikernel reads it when the system starts.
#pragma once
#include <algorithm>
#include <cstdlib>
#include <iterator>
#include <string>

#include "base/beside_root.h"

namespace idw::refresh_choice {

inline constexpr unsigned kOfThePhone = 60, kRates[] = {60, 90, 120};  // Hz
inline constexpr wchar_t kFile[] = L"refresh";

inline bool valid(unsigned long rate) { return std::find(std::begin(kRates), std::end(kRates), rate) != std::end(kRates); }
inline unsigned read(const std::wstring& root) {
  const unsigned long rate = strtoul(beside_root::read(root, kFile).c_str(), nullptr, 10);
  return valid(rate) ? static_cast<unsigned>(rate) : kOfThePhone;
}
inline bool write(const std::wstring& root, unsigned rate) {
  return valid(rate) && beside_root::write(root, kFile, std::to_string(rate));
}

}  // namespace idw::refresh_choice
