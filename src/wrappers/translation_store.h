// SPDX-License-Identifier: GPL-3.0-or-later

// The file that keeps the translations of the system libraries from one session to the next.
#pragma once
#include <cstdint>
#include <vector>

#include <windows.h>

namespace idw::translation_store {

// Opens it, for this session alone; null when that cannot be. The key stands for this program where
// it is loaded, the processor, and `guest_code`.
//
// `first`, if not null: gets the blocks to translate before the others, from the file `path`.first,
// where there is one for this guest code: `guest_code`, then their locations.
HANDLE open(const wchar_t* path, uint64_t guest_code, uint64_t* key, std::vector<uint64_t>* first = nullptr);

}  // namespace idw::translation_store
