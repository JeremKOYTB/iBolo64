// SPDX-License-Identifier: GPL-3.0-or-later

// getattrlist(): the attributes of a file, packed as the caller's list asks for them.
#pragma once
#include <cstdint>
#include <vector>

#include "ikernel/file_info.h"
#include "ikernel/path.h"

namespace idw::ikernel::attributes {

struct List {
  uint16_t count, reserved;
  uint32_t common, volume, directory, file, fork;
};
static_assert(sizeof(List) == 24);

inline constexpr uint64_t kNoFollow = 0x1, kReportFullSize = 0x4, kPackInvalid = 0x8, kExtended = 0x20,
                          kNoFollowAny = 0x800;
inline constexpr uint32_t kName = 0x1, kReturned = 0x80000000u;

// Packs a record, its length first. 0 or a Darwin errno.
int pack(const path::Resolved& file, const FileInfo& info, const List& list, uint64_t options,
         std::vector<uint8_t>* out);

}  // namespace idw::ikernel::attributes
