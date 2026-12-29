// SPDX-License-Identifier: GPL-3.0-or-later

// Whether iOS hears the PC's microphone. Only when the file "microphone" beside a system's root
// says "on": else it records silence. ikernel looks at it all the time that iOS records.
#pragma once
#include <string>

#include "base/beside_root.h"

namespace idw::microphone_choice {

inline constexpr wchar_t kFile[] = L"microphone";

inline bool read(const std::wstring& root) { return beside_root::read(root, kFile) == "on"; }
inline bool write(const std::wstring& root, bool on) { return beside_root::write(root, kFile, on ? "on" : ""); }

}  // namespace idw::microphone_choice
