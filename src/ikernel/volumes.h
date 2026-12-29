// SPDX-License-Identifier: GPL-3.0-or-later

// The guest's mounted volumes. All of them are directories of the one root on the host.
#pragma once
#include <cstdint>
#include <string>

namespace idw::ikernel::volumes {

struct Volume {
  const char* on;
  const char* type;
  const char* from;
  uint32_t flags;
  int32_t device;  // st_dev, and the first word of the fsid
  uint16_t role;   // APFS volume role
};
inline constexpr int kCount = 6;
extern const Volume kVolumes[kCount];

const Volume& of(const std::string& guest);
bool is_root(const Volume& volume, const std::string& guest);
const Volume* by_device(int32_t device);

inline constexpr uint64_t kRootInode = 2;
inline constexpr uint32_t kTypeApfs = 0x1A, kTypeOther = 0x13;
uint32_t type_number(const Volume& volume);

struct Space {
  uint64_t total, free, available;  // bytes
};
Space space_of(const Volume& volume);

// Darwin's struct statfs with 64-bit inode numbers.
inline constexpr uint32_t kStatfsSize = 2168;
void fill_statfs(const Volume& volume, uint8_t out[kStatfsSize]);

}  // namespace idw::ikernel::volumes
