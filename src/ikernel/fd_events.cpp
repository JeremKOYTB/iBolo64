// SPDX-License-Identifier: GPL-3.0-or-later

#include "xnu/fd_events.h"

#include <windows.h>

#include <memory>

#include "ikernel/channels.h"
#include "ikernel/file_table.h"
#include "ikernel/necp.h"
#include "kernel/ipc.h"
#include "kernel/kevent.h"
#include "xnu/shm.h"

namespace idroid::fd_events {
namespace {

using namespace idw::ikernel;

std::atomic<uint32_t>* g_words;  // one for each task
std::atomic<bool> g_queue_watched{false};

void state_of_file(files::File& file, State* out) {
  constexpr uint32_t kAccessMode = 3, kWriteOnly = 1;
  const uint32_t mode = file.flags & kAccessMode;
  out->readable = mode != kWriteOnly;
  out->writable = mode != 0;
  switch (file.kind) {
    case files::Kind::kFile: {
      LARGE_INTEGER zero{}, at{}, size{};
      if (SetFilePointerEx(file.handle, zero, &at, FILE_CURRENT) && GetFileSizeEx(file.handle, &size))
        out->read_bytes = size.QuadPart - at.QuadPart;
      break;
    }
    case files::Kind::kPipe: {
      DWORD ready = 0;
      if (mode == kWriteOnly) {
        out->write_room = 512;
      } else if (PeekNamedPipe(file.handle, nullptr, 0, nullptr, &ready, nullptr)) {
        out->readable = ready != 0;
        out->read_bytes = ready;
      } else {
        out->read_end = true;
      }
      break;
    }
    case files::Kind::kQueue:
      out->readable = kevent::queue_ready(file.queue);
      out->writable = false;
      break;
    case files::Kind::kChannel: channels::state(file.channel, out); break;
    case files::Kind::kNetworkPaths:
      out->readable = necp::readable(*file.paths);
      out->writable = false;
      break;
    default: break;
  }
}

}  // namespace

void init() { shm::root(g_words, ipc::kMaxTasks); }

bool state(int fd, State* out) {
  const files::FileRef file = files::file_of(static_cast<uint32_t>(fd));
  if (!file) return false;
  *out = {};
  state_of_file(*file, out);
  return true;
}

std::atomic<uint32_t>* changes() { return &g_words[ipc::current_task()]; }
void changed(int task) {
  g_words[task].fetch_add(1);
  shm::futex_wake_all(&g_words[task]);
}
void changed() { changed(ipc::current_task()); }

bool watch(int fd) {
  const files::FileRef file = files::file_of(static_cast<uint32_t>(fd));
  if (!file) return true;
  if (file->kind == files::Kind::kQueue) g_queue_watched = true;
  if (file->kind == files::Kind::kChannel) channels::watch(file->channel);
  return file->kind != files::Kind::kPipe;
}

int queue_of(int fd) {
  const files::FileRef file = files::file_of(static_cast<uint32_t>(fd));
  return file && file->kind == files::Kind::kQueue ? file->queue : -1;
}
int install_queue(int queue) {
  auto file = std::make_shared<files::File>();
  file->kind = files::Kind::kQueue;
  file->queue = queue;
  const files::Result r = files::install(std::move(file), true);
  return r.error ? -1 : static_cast<int>(r.value);
}
void queue_changed() {
  if (g_queue_watched.load()) changed();
}
void close_queues() {
  for (const files::Listed& open : files::open_files())
    if (open.file->kind == files::Kind::kQueue) {
      open.file->queue = -1;
      files::close_file(static_cast<uint32_t>(open.fd));
    }
}

}  // namespace idroid::fd_events
