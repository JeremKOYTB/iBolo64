// SPDX-License-Identifier: GPL-3.0-or-later

#include "ikernel/file_events.h"

#include <cstring>
#include <vector>

#include "ikernel/channels.h"
#include "ikernel/commpage.h"
#include "xnu/shm.h"

namespace idw::ikernel::file_events {
namespace {

namespace shm = idroid::shm;

constexpr int kEnospc = 28;
constexpr int32_t kLost = 999;  // FSE_EVENTS_DROPPED
enum Tag : uint16_t { kString = 2, kInt64 = 5, kInode = 7, kUser = 8, kDevice = 9, kMode = 10, kGroup = 11, kFileInfo = 12, kDone = 0xB33F };

struct Watcher {
  uint32_t channel;  // 0: free
  uint64_t serial;   // the channel's: numbers are used again
  uint32_t wanted;
  bool compact, lost;
  uint64_t last;
};
struct Table {
  shm::Lock lock;
  Watcher all[8];  // as many as on XNU
};
Table* g_table;

class Record {
 public:
  Record(int32_t type) {
    put(type);
    put(int32_t{0});  // the process: unknown
  }
  void add(Tag tag, const void* data, size_t size) {
    put(tag);
    put(static_cast<uint16_t>(size));
    put_bytes(data, size);
  }
  template <typename T>
  void add(Tag tag, T value) { add(tag, &value, sizeof value); }
  void add(const Named& file, bool compact) {
    add(kString, file.path.c_str(), file.path.size() + 1);
    const FileInfo& i = file.info;
    const uint32_t document = 0;
    if (compact) {
      struct {
        uint64_t inode;
        int32_t device;
        uint32_t mode, uid, document;
      } const all{i.inode, i.device, i.mode, i.uid, document};
      static_assert(sizeof all == 24);
      add(kFileInfo, all);
      return;
    }
    add(kDevice, i.device);
    add(kInode, i.inode);
    add(kMode, uint32_t{i.mode});
    add(kUser, i.uid);
    add(kGroup, document);  // so it is on XNU
  }
  const std::vector<uint8_t>& finish() {
    put(kDone);
    return bytes_;
  }

 private:
  template <typename T>
  void put(T value) { put_bytes(&value, sizeof value); }
  void put_bytes(const void* data, size_t size) {
    const auto* const b = static_cast<const uint8_t*>(data);
    bytes_.insert(bytes_.end(), b, b + size);
  }
  std::vector<uint8_t> bytes_;
};

// The rest runs with the lock held.

Watcher* find(uint32_t channel) {
  for (Watcher& w : g_table->all)
    if (w.channel == channel && channels::info(channel).serial == w.serial) return &w;
  return nullptr;
}

void give(Watcher& w, const std::vector<uint8_t>& record) {
  if (w.lost) {
    Record lost(kLost);
    const auto& bytes = lost.finish();
    if (channels::deliver(w.channel, w.serial, bytes.data(), bytes.size()) == channels::Delivered::kYes) w.lost = false;
  }
  switch (channels::deliver(w.channel, w.serial, record.data(), record.size())) {
    case channels::Delivered::kYes: w.last = commpage::absolute_time(); break;
    case channels::Delivered::kNoRoom: w.lost = true; break;
    case channels::Delivered::kGone: w = {}; break;
  }
}

}  // namespace

void init() { shm::root(g_table); }

int add(uint32_t channel, uint32_t wanted) {
  shm::Hold hold(g_table->lock);
  for (Watcher& w : g_table->all) {
    if (w.channel && channels::exists(w.channel, w.serial)) continue;
    w = {channel, channels::info(channel).serial, wanted, false, false, 0};
    return 0;
  }
  return kEnospc;
}

void want_compact(uint32_t channel) {
  shm::Hold hold(g_table->lock);
  if (Watcher* const w = find(channel)) w->compact = true;
}

uint64_t last_event(uint32_t channel) {
  shm::Hold hold(g_table->lock);
  const Watcher* const w = find(channel);
  return w ? w->last : 0;
}

void report(Type type, const Named& file, const Named* to) {
  shm::Hold hold(g_table->lock);
  for (Watcher& w : g_table->all) {
    if (!w.channel || !(w.wanted >> static_cast<int>(type) & 1)) continue;
    Record record(static_cast<int32_t>(type));
    record.add(file, w.compact);
    if (to) record.add(*to, w.compact);
    record.add(kInt64, commpage::absolute_time());
    give(w, record.finish());
  }
}

void report_lost() {
  shm::Hold hold(g_table->lock);
  Record record(kLost);
  const auto& bytes = record.finish();
  for (Watcher& w : g_table->all)
    if (w.channel) give(w, bytes);
}

}  // namespace idw::ikernel::file_events