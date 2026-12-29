// SPDX-License-Identifier: GPL-3.0-or-later

#include "ikernel/semaphores.h"

#include <atomic>
#include <cstring>

#include "ikernel/file_table.h"
#include "kernel/gen/trap_names.inc"
#include "vm/guest_space.h"
#include "xnu/shm.h"

namespace idw::ikernel::semaphores {
namespace {

using namespace idroid::gen;
using files::Result;
namespace shm = idroid::shm;

constexpr int kEnoent = 2, kEintr = 4, kEfault = 14, kEexist = 17, kEinval = 22, kEnospc = 28, kEagain = 35, kEnametoolong = 63;
constexpr uint32_t kCreate = 0x200, kExclusive = 0x800;
constexpr size_t kNameSize = 32;  // PSEMNAMLEN and the end
constexpr int kMaxSemaphores = 4096;

// One without a name lives on for those who have it open. Its place is taken again only when
// no other is left.
struct Semaphore {
  char name[kNameSize];
  bool used;
  uint64_t unlinked;  // when, in unlinks
  std::atomic<uint32_t> value;
};
struct Table {
  shm::Lock lock;
  uint64_t unlinks;
  Semaphore all[kMaxSemaphores];
};
Table* g_table;

int copy_name(uint64_t address, char (&name)[kNameSize]) {
  for (size_t i = 0; i < kNameSize; ++i) {
    if (!guest_space::copy_in(&name[i], address + i, 1)) return kEfault;
    if (!name[i]) return i ? 0 : kEinval;
  }
  return kEnametoolong;
}

Semaphore* find(const char* name) {
  for (Semaphore& s : g_table->all)
    if (s.used && !s.unlinked && !strcmp(s.name, name)) return &s;
  return nullptr;
}

// sem_open(name, flags, mode, value)
Result open(const uint64_t* a) {
  char name[kNameSize];
  if (const int error = copy_name(a[0], name)) return {error};
  const auto flags = static_cast<uint32_t>(a[1]);
  int index;
  {
    shm::Hold hold(g_table->lock);
    Semaphore* s = find(name);
    if (s && (flags & kCreate) && (flags & kExclusive)) return {kEexist};
    if (!s) {
      if (!(flags & kCreate)) return {kEnoent};
      if (static_cast<int32_t>(a[3]) < 0) return {kEinval};
      for (Semaphore& other : g_table->all) {
        if (!other.used) {
          s = &other;
          break;
        }
        if (other.unlinked && (!s || other.unlinked < s->unlinked)) s = &other;
      }
      if (!s) return {kEnospc};
      memcpy(s->name, name, sizeof name);
      s->used = true;
      s->unlinked = 0;
      s->value = static_cast<uint32_t>(a[3]);
    }
    index = static_cast<int>(s - g_table->all);
  }
  auto file = std::make_shared<files::File>();
  file->kind = files::Kind::kSemaphore;
  file->queue = index;
  return files::install(std::move(file), true);
}

Result unlink(uint64_t address) {
  char name[kNameSize];
  if (const int error = copy_name(address, name)) return {error};
  shm::Hold hold(g_table->lock);
  Semaphore* const s = find(name);
  if (!s) return {kEnoent};
  s->unlinked = ++g_table->unlinks;
  return {};
}

int take(std::atomic<uint32_t>& value, bool wait) {
  for (;;) {
    uint32_t left = value.load();
    if (left) {
      if (value.compare_exchange_weak(left, left - 1)) return 0;
      continue;
    }
    if (!wait) return kEagain;
    bool interrupted = false;
    shm::wait(&value, 0, -1, &interrupted);
    if (interrupted) return kEintr;
  }
}

}  // namespace

void init() { shm::root(g_table); }

bool call(int number, const uint64_t* a, Result* result) {
  switch (number) {
    case B_sem_open: *result = open(a); return true;
    case B_sem_unlink: *result = unlink(a[0]); return true;
    case B_sem_close: case B_sem_wait: case B_sem_wait_nocancel: case B_sem_trywait: case B_sem_post: {
      const files::FileRef file = files::file_of(static_cast<uint32_t>(a[0]));
      if (!file || file->kind != files::Kind::kSemaphore) {
        *result = {kEinval};
        return true;
      }
      std::atomic<uint32_t>& value = g_table->all[file->queue].value;
      if (number == B_sem_close) {
        *result = files::close_file(static_cast<uint32_t>(a[0]));
      } else if (number == B_sem_post) {
        value.fetch_add(1);
        shm::futex_wake_one(&value);
        *result = {};
      } else {
        *result = {take(value, number != B_sem_trywait)};
      }
      return true;
    }
    default: return false;
  }
}

}  // namespace idw::ikernel::semaphores
