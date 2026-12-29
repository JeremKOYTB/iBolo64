// SPDX-License-Identifier: GPL-3.0-or-later
//
// The volumes and what they report follow iDroid's kernel/bsd_fs.cpp (GPL-3.0-or-later).

#include "ikernel/volumes.h"

#include <windows.h>

#include <cstring>

#include "ikernel/path.h"

namespace idw::ikernel::volumes {
namespace {
constexpr uint32_t kReadOnly = 0x1, kNoSuid = 0x8, kNoDevices = 0x10, kLocal = 0x1000, kRootFs = 0x4000,
                   kVolfs = 0x8000, kDontBrowse = 0x100000, kJournaled = 0x800000, kSnapshot = 0x40000000;
constexpr uint32_t kData = kNoSuid | kNoDevices | kLocal | kVolfs | kJournaled;
}  // namespace

const Volume kVolumes[kCount] = {
    {"/", "apfs", "com.apple.os.update-0000000000000000@/dev/disk0s1s1",
     kReadOnly | kLocal | kRootFs | kVolfs | kJournaled | kSnapshot, 0x1000001, 0x0001},
    {"/dev", "devfs", "devfs", kLocal | kDontBrowse, 0x2000002, 0},
    {"/private/var", "apfs", "/dev/disk0s1s2", kData, 0x1000002, 0x0040},
    {"/private/preboot", "apfs", "/dev/disk0s1s3", kData, 0x1000003, 0x0010},
    {"/System/Cryptexes/OS", "apfs", "/dev/disk2s1",
     kReadOnly | kNoSuid | kNoDevices | kLocal | kVolfs | kDontBrowse, 0x1000004, 0},
    {"/private/var/hardware", "apfs", "/dev/disk0s1s7", kData | kDontBrowse, 0x1000005, 0x0140},
};

const Volume& of(const std::string& guest) {
  const Volume* best = &kVolumes[0];
  size_t length = 1;
  for (const Volume& v : kVolumes) {
    const size_t n = strlen(v.on);
    if (n > length && !guest.compare(0, n, v.on) && (guest.size() == n || guest[n] == '/')) {
      best = &v;
      length = n;
    }
  }
  return *best;
}

bool is_root(const Volume& volume, const std::string& guest) { return guest == volume.on; }

const Volume* by_device(int32_t device) {
  for (const Volume& v : kVolumes)
    if (v.device == device) return &v;
  return nullptr;
}

uint32_t type_number(const Volume& volume) { return strcmp(volume.type, "apfs") ? kTypeOther : kTypeApfs; }

Space space_of(const Volume& volume) {
  path::Resolved root;
  ULARGE_INTEGER available{}, total{}, free{};
  if (path::resolve(volume.on, true, &root) || !GetDiskFreeSpaceExW(root.host.c_str(), &available, &total, &free))
    return {};
  // The volumes share one host disk. What is used on it counts once, on the data volume.
  if (&volume == &kVolumes[0]) free = total;
  return {total.QuadPart, free.QuadPart, available.QuadPart};
}

void fill_statfs(const Volume& volume, uint8_t out[kStatfsSize]) {
  memset(out, 0, kStatfsSize);
  constexpr uint32_t kBlock = 4096;
  const Space s = space_of(volume);
  const uint32_t sizes[2] = {kBlock, 1 << 20};
  const uint64_t counts[5] = {s.total / kBlock, s.free / kBlock, s.available / kBlock, s.total / kBlock,
                              s.free / kBlock};
  const uint32_t type = type_number(volume);
  const uint32_t fsid[2] = {static_cast<uint32_t>(volume.device), type};
  memcpy(out, sizes, sizeof sizes);
  memcpy(out + 8, counts, sizeof counts);
  memcpy(out + 48, fsid, sizeof fsid);
  memcpy(out + 60, &type, 4);
  memcpy(out + 64, &volume.flags, 4);
  memcpy(out + 72, volume.type, strlen(volume.type));
  memcpy(out + 88, volume.on, strlen(volume.on));
  memcpy(out + 1112, volume.from, strlen(volume.from));
}

}  // namespace idw::ikernel::volumes
