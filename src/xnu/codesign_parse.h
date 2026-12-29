// SPDX-License-Identifier: GPL-3.0-or-later

// What kernel/sandbox.h needs of iDroid's kernel/codesign_parse.h.
#pragma once
#include <cstddef>
#include <cstdint>
#include <cstdlib>

namespace idroid::trap::codesign_parse {

void sha256(const uint8_t* data, size_t size, uint8_t out[32]);

}  // namespace idroid::trap::codesign_parse
