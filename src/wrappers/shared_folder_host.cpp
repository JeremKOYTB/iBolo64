// SPDX-License-Identifier: GPL-3.0-or-later

#include "wrappers/shared_folder_host.h"

#include <windows.h>

#include <optional>
#include <string>

#include "ikernel/file_events.h"
#include "ikernel/path.h"
#include "ikernel/volumes.h"
#include "xnu/signals.h"

namespace idw::shared_folder_host {
namespace {

namespace events = ikernel::file_events;
namespace path = ikernel::path;

constexpr DWORD kRetry = 2000;  // ms, while there is no such folder
constexpr DWORD kChanges = FILE_NOTIFY_CHANGE_FILE_NAME | FILE_NOTIFY_CHANGE_DIR_NAME | FILE_NOTIFY_CHANGE_LAST_WRITE | FILE_NOTIFY_CHANGE_SIZE;

alignas(8) uint8_t g_buffer[64 * 1024];

events::Named named(const std::string& folder, const FILE_NOTIFY_EXTENDED_INFORMATION& change) {
  events::Named out;
  out.path = folder;
  const wchar_t* const name = change.FileName;
  const size_t size = change.FileNameLength / sizeof(wchar_t);
  for (size_t at = 0; at < size;) {
    size_t end = at;
    while (end < size && name[end] != L'\\') ++end;
    out.path += '/' + path::guest_name(name + at, end - at);
    at = end + 1;
  }
  // The file may be gone, so this is what the change itself tells.
  const bool directory = change.FileAttributes & FILE_ATTRIBUTE_DIRECTORY;
  out.info.device = ikernel::volumes::of(out.path).device;
  out.info.inode = static_cast<uint64_t>(change.FileId.QuadPart);
  out.info.mode = directory ? ikernel::kModeDirectory | 0755 : ikernel::kModeRegular | 0644;
  out.info.uid = out.info.gid = 501;
  return out;
}

void tell(const std::string& folder) {
  std::optional<events::Named> old;
  std::string modified;
  const uint8_t* at = g_buffer;
  for (;;) {
    const auto& change = *reinterpret_cast<const FILE_NOTIFY_EXTENDED_INFORMATION*>(at);
    const events::Named file = named(folder, change);
    const bool directory = change.FileAttributes & FILE_ATTRIBUTE_DIRECTORY;
    if (change.Action != FILE_ACTION_MODIFIED) modified.clear();
    switch (change.Action) {
      case FILE_ACTION_ADDED: events::report(directory ? events::Type::kDirectoryCreated : events::Type::kCreated, file); break;
      case FILE_ACTION_REMOVED: events::report(events::Type::kDeleted, file); break;
      case FILE_ACTION_RENAMED_OLD_NAME: old = file; break;
      case FILE_ACTION_RENAMED_NEW_NAME:
        if (old) events::report(events::Type::kRenamed, *old, &file);
        else events::report(directory ? events::Type::kDirectoryCreated : events::Type::kCreated, file);
        old.reset();
        break;
      case FILE_ACTION_MODIFIED:  // a directory's comes with that of what is in it
        if (!directory && file.path != modified) events::report(events::Type::kModified, file);
        modified = file.path;
        break;
      default: break;
    }
    if (!change.NextEntryOffset) break;
    at += change.NextEntryOffset;
  }
  if (old) events::report(events::Type::kDeleted, *old);
}

void* watch(void*) {
  const std::wstring place = path::beside_root(L"shared");
  for (;; Sleep(kRetry)) {
    const HANDLE folder = CreateFileW(place.c_str(), FILE_LIST_DIRECTORY, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                                      nullptr, OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS, nullptr);
    if (folder == INVALID_HANDLE_VALUE) continue;
    std::string guest;
    DWORD size;
    // It may be moved. One that is not in the root is none of iOS's.
    while (!path::path_of_handle(folder, &guest) &&
           ReadDirectoryChangesExW(folder, g_buffer, sizeof g_buffer, TRUE, kChanges, &size, nullptr, nullptr,
                                   ReadDirectoryNotifyExtendedInformation)) {
      if (size) tell(guest);
      else events::report_lost();
    }
    CloseHandle(folder);
  }
}

}  // namespace

bool start() { return idroid::start_kernel_thread(watch); }

}  // namespace idw::shared_folder_host