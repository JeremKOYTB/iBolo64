// SPDX-License-Identifier: GPL-3.0-or-later

#include "ikernel/file_table.h"

#include "ikernel/channels.h"
#include "ikernel/file_locks.h"
#include "kernel/kevent.h"

namespace idw::ikernel::files {
namespace {

constexpr int kEbadf = 9, kEmfile = 24;

SRWLOCK g_lock = SRWLOCK_INIT;
std::vector<Descriptor> g_table;

Descriptor* find(uint64_t fd) {
  const uint32_t i = static_cast<uint32_t>(fd);
  return i < g_table.size() && g_table[i].file ? &g_table[i] : nullptr;
}

}  // namespace

File::~File() {
  if (lock_owner) file_locks::closed(lock_owner);
  if (handle != INVALID_HANDLE_VALUE) CloseHandle(handle);
  if (kind == Kind::kQueue && queue >= 0) idroid::kevent::queue_closed(queue);  // not of a semaphore
  if (channel) channels::release(channel);
}

FileRef file_of(uint64_t fd) {
  Guard guard(g_lock);
  const Descriptor* d = find(fd);
  return d ? d->file : nullptr;
}

Result install(FileRef file, bool close_on_exec, uint32_t from) {
  Guard guard(g_lock);
  uint32_t i = from;
  while (i < g_table.size() && g_table[i].file) ++i;
  if (i >= kMaxFiles) return {kEmfile};
  if (i >= g_table.size()) g_table.resize(i + 1);
  g_table[i] = {std::move(file), close_on_exec};
  return {0, i};
}

Result install_at(uint32_t fd, FileRef file) {
  if (fd >= kMaxFiles) return {kEbadf};
  idroid::kevent::fd_closed(static_cast<int>(fd));
  {
    Guard guard(g_lock);
    if (fd >= g_table.size()) g_table.resize(fd + 1);
    g_table[fd].file.swap(file);
    g_table[fd].close_on_exec = false;
  }
  if (file) file_locks::closing(*file);
  return {0, fd};  // the old file is closed only now, after the lock
}

Result close_file(uint64_t fd) {
  idroid::kevent::fd_closed(static_cast<int>(static_cast<uint32_t>(fd)));
  FileRef file;  // closed after the lock is gone
  {
    Guard guard(g_lock);
    Descriptor* d = find(fd);
    if (!d) return {kEbadf};
    file = std::move(d->file);
    *d = {};
  }
  file_locks::closing(*file);
  return {};
}

bool close_on_exec(uint64_t fd) {
  Guard guard(g_lock);
  const Descriptor* d = find(fd);
  return d && d->close_on_exec;
}
void set_close_on_exec(uint64_t fd, bool on) {
  Guard guard(g_lock);
  if (Descriptor* d = find(fd)) d->close_on_exec = on;
}

std::vector<Descriptor> descriptors() {
  Guard guard(g_lock);
  return g_table;
}
void adopt(std::vector<Descriptor> table) {
  Guard guard(g_lock);
  g_table = std::move(table);
}

std::vector<Listed> open_files() {
  std::vector<Listed> out;
  Guard guard(g_lock);
  for (size_t i = 0; i < g_table.size(); ++i)
    if (g_table[i].file) out.push_back({static_cast<int32_t>(i), g_table[i].file});
  return out;
}

}  // namespace idw::ikernel::files
