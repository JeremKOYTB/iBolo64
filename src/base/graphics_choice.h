// SPDX-License-Identifier: GPL-3.0-or-later

// Whether the graphics card draws for iOS. It does, unless the file "graphics" beside a system's root
// says "off": then the processor draws, which is slower. ikernel reads it when the system starts.
#pragma once
#include <string>

#include "base/beside_root.h"

namespace idw::graphics_choice {

inline constexpr wchar_t kFile[] = L"graphics";

inline bool read(const std::wstring& root) { return beside_root::read(root, kFile) != "off"; }
inline bool write(const std::wstring& root, bool on) { return beside_root::write(root, kFile, on ? "" : "off"); }

}  // namespace idw::graphics_choice
