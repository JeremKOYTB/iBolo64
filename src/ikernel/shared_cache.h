// SPDX-License-Identifier: GPL-3.0-or-later

// The dyld shared cache: every system library, linked at fixed addresses, as private
// views of its files.
#pragma once
#include <cstdint>
#include <string>

namespace idw::ikernel::shared_cache {

struct Info {
  uint64_t base = 0;
  uint64_t size = 0;
  uint64_t inode = 0;  // of the main file, as the guest's stat() reports it, with its device
  int32_t device = 0;
  std::string path;    // guest path of the main file
};

// Maps the cache of the root. Returns 0 or a Darwin errno.
int map(Info* out);

// Stands for the code of the root's cache as map() makes it: another when any of its files changed.
// 0 when there is none.
uint64_t signature();

// The mapped cache; base 0 when there is none.
const Info& info();

}  // namespace idw::ikernel::shared_cache
