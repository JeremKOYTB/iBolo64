// SPDX-License-Identifier: GPL-3.0-or-later

#include "ikernel/parcels.h"

#include <algorithm>
#include <cstring>
#include <utility>

#include "ikernel/channels.h"
#include "xnu/fileport.h"
#include "xnu/memobj.h"
#include "xnu/shm.h"

namespace idw::ikernel::parcels {
namespace {

constexpr int kEbadf = 9, kEinval = 22, kEnfile = 23, kEopnotsupp = 102;
constexpr uint32_t kMaxParcels = 16384;

struct Parcel {
  bool used;
  files::Kind kind;
  files::Device device;
  uint32_t flags, channel;
  HANDLE handle;  // in the keeper
  char guest_path[1024];
};
struct Table {
  idroid::shm::Lock lock;
  Parcel* parcels[kMaxParcels];
};
Table* g_table;

// Copies or closes a handle between this process and the keeper.
struct Keeper {
  Keeper() : process(idroid::memobj::open_keeper()) {}
  ~Keeper() {
    if (process) CloseHandle(process);
  }
  Keeper(const Keeper&) = delete;
  const HANDLE process;
};

}  // namespace

void init() { idroid::shm::root(g_table); }

int make(const files::File& file, uint32_t* parcel) {
  if (file.kind == files::Kind::kQueue || file.kind == files::Kind::kNetworkPaths) return kEopnotsupp;
  auto* const p = idroid::shm::make<Parcel>();
  if (!p) return kEnfile;
  p->used = true;
  p->kind = file.kind;
  p->device = file.device;
  p->flags = file.flags;
  p->handle = INVALID_HANDLE_VALUE;
  const size_t n = std::min(file.guest_path.size(), sizeof p->guest_path - 1);
  memcpy(p->guest_path, file.guest_path.data(), n);
  if (file.handle != INVALID_HANDLE_VALUE) {
    const Keeper keeper;
    if (!DuplicateHandle(GetCurrentProcess(), file.handle, keeper.process, &p->handle, 0, FALSE, DUPLICATE_SAME_ACCESS)) {
      idroid::shm::free(p);
      return kEbadf;
    }
  }
  if ((p->channel = file.channel)) channels::hold_for_parcel(p->channel);
  {
    idroid::shm::Hold hold(g_table->lock);
    for (uint32_t i = 1; i < kMaxParcels; ++i)
      if (!g_table->parcels[i]) {
        g_table->parcels[i] = p;
        *parcel = i;
        return 0;
      }
  }
  if (p->channel) channels::release_from_parcel(p->channel);
  idroid::shm::free(p);
  return kEnfile;
}

int open(uint32_t parcel, files::FileRef* out) {
  if (!parcel || parcel >= kMaxParcels) return kEinval;
  auto file = std::make_shared<files::File>();
  idroid::shm::Hold hold(g_table->lock);
  const Parcel* const p = g_table->parcels[parcel];
  if (!p) return kEinval;
  if (p->handle != INVALID_HANDLE_VALUE) {
    const Keeper keeper;
    if (!DuplicateHandle(keeper.process, p->handle, GetCurrentProcess(), &file->handle, 0, TRUE, DUPLICATE_SAME_ACCESS)) {
      file->handle = INVALID_HANDLE_VALUE;
      return kEbadf;
    }
  }
  file->kind = p->kind;
  file->device = p->device;
  file->flags = p->flags;
  file->guest_path = p->guest_path;
  if (p->channel) {
    channels::hold_for_this(p->channel);
    file->channel = p->channel;
  }
  *out = std::move(file);
  return 0;
}

void drop(uint32_t parcel) {
  Parcel* p;
  {
    idroid::shm::Hold hold(g_table->lock);
    p = std::exchange(g_table->parcels[parcel], nullptr);
  }
  if (!p) return;
  if (p->handle != INVALID_HANDLE_VALUE) {
    const Keeper keeper;
    DuplicateHandle(keeper.process, p->handle, nullptr, nullptr, 0, FALSE, DUPLICATE_CLOSE_SOURCE);
  }
  if (p->channel) channels::release_from_parcel(p->channel);
  idroid::shm::free(p);
}

}  // namespace idw::ikernel::parcels

void idroid::fileport::port_gone(uint64_t key) { idw::ikernel::parcels::drop(static_cast<uint32_t>(key)); }
