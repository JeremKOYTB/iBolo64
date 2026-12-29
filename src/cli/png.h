// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once
#include <cstdint>

namespace idw::png {

// Rows of BGRA without gaps, from the top; the alpha is not used.
bool write(const wchar_t* file, uint32_t width, uint32_t height, const void* pixels);

}  // namespace idw::png
