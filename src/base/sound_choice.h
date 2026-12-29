// SPDX-License-Identifier: GPL-3.0-or-later

// Whether the PC plays what iOS plays. It does, unless the file "sound" beside a system's root says
// "off": then iOS goes on as before, and the PC is silent. ikernel looks at it all the time that iOS plays.
#pragma once
#include <string>

#include "base/beside_root.h"

namespace idw::sound_choice {

inline constexpr wchar_t kFile[] = L"sound";

inline bool read(const std::wstring& root) { return beside_root::read(root, kFile) != "off"; }
inline bool write(const std::wstring& root, bool on) { return beside_root::write(root, kFile, on ? "" : "off"); }

}  // namespace idw::sound_choice
