// SPDX-License-Identifier: GPL-3.0-or-later

#include "ikernel/file_locks.h"

#include <windows.h>

#include <algorithm>
#include <atomic>
#include <iterator>

#include "base/log.h"
#include "xnu/proc.h"
#include "xnu/shm.h"

namespace idw::ikernel::file_locks {
namespace {

namespace shm = idroid::shm;
using files::File;

constexpr int kEintr = 4, kEagain = 35, kEtimedout = 60, kEnolck = 77;
constexpr uint32_t kMaxLocks = 16384, kLists = 1024;
constexpr uint64_t kOpenFile = 1ull << 63;  // in an owner: not a process
constexpr uint64_t kWholeFile = 1ull << 63;  // in a file's number: the locks of flock()

struct Record {
  uint64_t file, owner;
  Range range;
  int32_t pid;    // who took it
  uint32_t next;  // index + 1
  bool exclusive;
};
struct Table {
  shm::Lock lock;
  std::atomic<uint32_t> ended;  // counts the locks that ended, for those who wait
  std::atomic<uint32_t> waiting;
  uint64_t owners;
  uint32_t used, unused;  // records ever taken; the first one given back, index + 1
  uint32_t lists[kLists];  // by file, index + 1
  Record records[kMaxLocks];
};
Table* g_table;
std::atomic<int32_t> g_locker;  // this process's id once it has taken a lock of its own; not a clone's

uint32_t* list_of(uint64_t file) { return &g_table->lists[(file ^ file >> 13 ^ file >> 41) % kLists]; }

uint64_t number_of(File& file) {
  uint64_t number = file.lock_file.load();
  if (number) return number;
  BY_HANDLE_FILE_INFORMATION information;
  if (!GetFileInformationByHandle(file.handle, &information)) return 0;
  number = (static_cast<uint64_t>(information.nFileIndexHigh) << 32 | information.nFileIndexLow) & ~kWholeFile;
  file.lock_file.store(number);
  return number;
}
// With the lock held.
uint64_t owner_of(File& file, bool of_open_file) {
  if (!of_open_file) return static_cast<uint64_t>(idroid::proc::self_pid());
  if (!file.lock_owner) file.lock_owner = kOpenFile | ++g_table->owners;
  return file.lock_owner;
}

bool overlap(const Range& a, const Range& b) { return a.first <= b.last && b.first <= a.last; }

const Record* conflict(uint64_t file, uint64_t owner, Type type, const Range& range) {
  for (uint32_t i = *list_of(file); i; i = g_table->records[i - 1].next) {
    const Record& r = g_table->records[i - 1];
    if (r.file == file && r.owner != owner && (r.exclusive || type == Type::kExclusive) && overlap(r.range, range)) return &r;
  }
  return nullptr;
}

bool add(const Record& record) {
  uint32_t i = g_table->unused;
  if (i) g_table->unused = g_table->records[i - 1].next;
  else if (g_table->used < kMaxLocks) i = ++g_table->used;
  else return false;
  uint32_t* const list = list_of(record.file);
  g_table->records[i - 1] = record;
  g_table->records[i - 1].next = *list;
  *list = i;
  return true;
}
// Ends the record that *link names.
void drop(uint32_t* link) {
  const uint32_t i = *link;
  Record& r = g_table->records[i - 1];
  *link = r.next;
  r = {};
  r.next = g_table->unused;
  g_table->unused = i;
}

void tell() {
  g_table->ended.fetch_add(1);
  if (g_table->waiting.load()) shm::futex_wake_all(&g_table->ended);
}

// What the owner had in the range gives way to the new lock.
int replace(uint64_t file, uint64_t owner, Type type, Range range) {
  if (g_table->used >= kMaxLocks - 2 && !g_table->unused && type != Type::kNone) return kEnolck;
  bool ended = false;
  Record parts[2];
  size_t count = 0;
  for (uint32_t* link = list_of(file); *link;) {
    Record& r = g_table->records[*link - 1];
    const bool same = type != Type::kNone && r.exclusive == (type == Type::kExclusive);
    const bool touches = r.range.first <= range.last + 1 && range.first <= r.range.last + 1;
    if (r.file != file || r.owner != owner || !(same ? touches : overlap(r.range, range))) {
      link = &r.next;
      continue;
    }
    if (same) {
      range.first = std::min(range.first, r.range.first);
      range.last = std::max(range.last, r.range.last);
    } else {
      ended = true;
      // At most one record reaches out at each side.
      if (r.range.first < range.first) parts[count] = r, parts[count++].range.last = range.first - 1;
      if (r.range.last > range.last) parts[count] = r, parts[count++].range.first = range.last + 1;
    }
    drop(link);
  }
  bool ok = true;
  for (size_t i = 0; i < count; ++i) ok &= add(parts[i]);
  if (type != Type::kNone) ok &= add({file, owner, range, idroid::proc::self_pid(), 0, type == Type::kExclusive});
  if (!ok) logf("ikernel: too many file locks");
  if (ended) tell();
  return ok ? 0 : kEnolck;
}

template <typename F>
void drop_where(uint32_t* list, F gone) {
  bool any = false;
  for (uint32_t* link = list; *link;) {
    if (gone(g_table->records[*link - 1])) drop(link), any = true;
    else link = &g_table->records[*link - 1].next;
  }
  if (any) tell();
}

int set(uint64_t number, File& file, bool of_open_file, Type type, const Range& range, int64_t wait_ns) {
  const ULONGLONG start = GetTickCount64();
  for (;;) {
    uint32_t seen;
    {
      shm::Hold hold(g_table->lock);
      const uint64_t owner = owner_of(file, of_open_file);
      if (type == Type::kNone || !conflict(number, owner, type, range)) {
        if (!of_open_file && type != Type::kNone) g_locker = idroid::proc::self_pid();
        return replace(number, owner, type, range);
      }
      if (wait_ns == kNoWait) return kEagain;
      seen = g_table->ended.load();
      g_table->waiting.fetch_add(1);
    }
    int64_t left = kForever;
    if (wait_ns > 0) left = std::max<int64_t>(0, wait_ns - static_cast<int64_t>(GetTickCount64() - start) * 1000000);
    bool interrupted = false;
    if (left) shm::wait(&g_table->ended, seen, left, &interrupted);
    g_table->waiting.fetch_sub(1);
    if (interrupted) return kEintr;
    if (!left) return kEtimedout;
  }
}

}  // namespace

void init() { shm::root(g_table); }

int set(File& file, bool of_open_file, Type type, const Range& range, int64_t wait_ns) {
  return set(number_of(file), file, of_open_file, type, range, wait_ns);
}
int set_whole(File& file, Type type, bool wait) {
  return set(number_of(file) | kWholeFile, file, true, type, {}, wait ? kForever : kNoWait);
}

Conflict find(File& file, bool of_open_file, Type type, const Range& range) {
  const uint64_t number = number_of(file);
  shm::Hold hold(g_table->lock);
  const Record* const r = conflict(number, owner_of(file, of_open_file), type, range);
  if (!r) return {};
  return {r->exclusive ? Type::kExclusive : Type::kShared, r->range, r->owner & kOpenFile ? -1 : r->pid};
}

void closing(File& file) {
  if (file.kind != files::Kind::kFile || g_locker.load() != idroid::proc::self_pid()) return;
  const uint64_t number = number_of(file), owner = static_cast<uint64_t>(idroid::proc::self_pid());
  shm::Hold hold(g_table->lock);
  drop_where(list_of(number), [&](const Record& r) { return r.file == number && r.owner == owner; });
}

void closed(uint64_t owner) {
  shm::Hold hold(g_table->lock);
  const int32_t self = idroid::proc::self_pid();
  for (uint32_t& list : g_table->lists)
    if (list) drop_where(&list, [&](const Record& r) { return r.owner == owner && r.pid == self; });
}

void process_gone(int32_t pid) {
  shm::Hold hold(g_table->lock);
  for (uint32_t& list : g_table->lists)
    if (list) drop_where(&list, [&](const Record& r) { return r.pid == pid; });
}

}  // namespace idw::ikernel::file_locks