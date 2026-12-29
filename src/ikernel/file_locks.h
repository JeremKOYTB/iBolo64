// SPDX-License-Identifier: GPL-3.0-or-later

// The advisory locks on files, which all guest processes see: those of a process (fcntl) and
// those of an open file (flock, and fcntl's OFD commands). The host's own locks do not fit: they
// keep others from the bytes, belong to a handle and end only in the ranges they began with.
#pragma once
#include <cstdint>

#include "ikernel/file_table.h"

namespace idw::ikernel::file_locks {

void init();  // session.cpp

enum class Type { kNone, kShared, kExclusive };
struct Range {
  uint64_t first = 0, last = INT64_MAX;  // both within
};
struct Conflict {
  Type type = Type::kNone;  // kNone: there is none
  Range range;
  int32_t pid = 0;  // -1: of an open file
};
inline constexpr int64_t kNoWait = 0, kForever = -1;

// Sets or, with kNone, ends the lock of this process, or of the open file, on a range. Waits for
// others at most `wait_ns`. 0 or a Darwin errno: EAGAIN without waiting, ETIMEDOUT after it.
int set(files::File& file, bool of_open_file, Type type, const Range& range, int64_t wait_ns);
Conflict find(files::File& file, bool of_open_file, Type type, const Range& range);
// flock(): apart from the locks on ranges.
int set_whole(files::File& file, Type type, bool wait);

// This process closes a descriptor of the file: its own locks there end.
void closing(files::File& file);
// The open file is gone from this process.
void closed(uint64_t owner);
void process_gone(int32_t pid);

}  // namespace idw::ikernel::file_locks