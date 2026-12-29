// SPDX-License-Identifier: GPL-3.0-or-later

// What the watchers made with /dev/fsevents read: changes of files, in XNU's format. Only the
// folder shared with Windows is reported (wrappers/shared_folder_host.h).
#pragma once
#include <cstdint>
#include <string>

#include "ikernel/file_info.h"

namespace idw::ikernel::file_events {

// Called once in every process, after channels::init().
void init();

// A socket without a peer becomes a watcher of the event types in `wanted` (a bit for each).
// 0 or a Darwin errno.
int add(uint32_t channel, uint32_t wanted);
void want_compact(uint32_t channel);
uint64_t last_event(uint32_t channel);  // its time, 0: none

enum class Type : int32_t { kCreated = 0, kDeleted = 1, kRenamed = 3, kModified = 4, kDirectoryCreated = 7 };
struct Named {
  std::string path;
  FileInfo info;
};
// `to` for kRenamed.
void report(Type type, const Named& file, const Named* to = nullptr);
void report_lost();  // there were changes that nobody knows

}  // namespace idw::ikernel::file_events