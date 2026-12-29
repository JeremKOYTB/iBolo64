// SPDX-License-Identifier: GPL-3.0-or-later

#include "ikernel/audio.h"

#include "base/log.h"
#include "xnu/proc.h"
#include "xnu/shm.h"
#include "xnu/surface_memory.h"
#include "xnu/vm.h"

namespace idw::ikernel::audio {
namespace {

namespace shm = idroid::shm;
namespace memory = idroid::surface_memory;

constexpr uint64_t kPage = 16384;
constexpr uint32_t kClockType = 0, kStreamType = 0x10000000;  // the latter and the stream's id
constexpr int32_t kUnsupported = static_cast<int32_t>(0xe00002c7);

struct Shared {
  memory::Memory ring, clock;
  shm::Lock lock;
  // Who has it running. The audio server is the only client there is.
  uint64_t connection;
  int32_t pid;
  std::atomic<uint32_t> wanted, running;
};
Shared* g_devices;

constexpr uint64_t ring_size(Device d) { return uint64_t{kRingFrames} * frame_size(d); }

void want(Shared& d, bool on) {
  d.wanted.store(on);
  shm::futex_wake_all(&d.wanted);
}

}  // namespace

bool init() {
  if (!shm::root(g_devices, kDevices)) return true;
  for (uint32_t i = 0; i < kDevices; ++i)
    if (!memory::make(ring_size(static_cast<Device>(i)), &g_devices[i].ring) || !memory::make(kPage, &g_devices[i].clock))
      return false;
  return true;
}

int32_t call(Device device, uint64_t connection, uint32_t selector) {
  enum : uint32_t { kStart, kStop, kSetControl, kChangeConfiguration, kSetRate, kSetFormat, kSetActive,
                    kStartWithFlags = 10, kStopWithFlags, kSetDescription };
  Shared& d = g_devices[device];
  switch (selector) {
    case kStart: case kStartWithFlags: {
      shm::Hold hold(d.lock);
      d.connection = connection;
      d.pid = idroid::proc::self_pid();
      want(d, true);
      // The driver reads the clock right after this. The host has its own clock for a PC without the device.
      constexpr int64_t kPatience = 2'000'000'000;
      if (!d.running.load()) shm::wait(&d.running, 0, kPatience);
      return 0;
    }
    case kStop: case kStopWithFlags:
      close(device, connection);
      return 0;
    // There is one rate, one format and nothing to control.
    case kSetControl: case kChangeConfiguration: case kSetRate: case kSetFormat: case kSetActive: case kSetDescription:
      return 0;
    default:
      return kUnsupported;
  }
}

void close(Device device, uint64_t connection) {
  Shared& d = g_devices[device];
  shm::Hold hold(d.lock);
  if (d.connection != connection || d.pid != idroid::proc::self_pid()) return;
  d.pid = 0;
  want(d, false);
}

uint64_t map(Device device, uint32_t type, uint64_t* size) {
  const Shared& d = g_devices[device];
  if (type != kClockType && type != kStreamType + kStream) return 0;
  *size = type == kClockType ? kPage : ring_size(device);
  return memory::map(type == kClockType ? d.clock : d.ring, *size);
}
void unmap(Device device, uint32_t type, uint64_t address) {
  idroid::vm::deallocate(address, type == kClockType ? kPage : ring_size(device));
}

bool attach(Device device, Ring* out) {
  const Shared& d = g_devices[device];
  out->samples = static_cast<float*>(memory::map_in_host(d.ring, ring_size(device)));
  out->clock = static_cast<Clock*>(memory::map_in_host(d.clock, kPage));
  return out->samples && out->clock;
}

bool wanted(Device device) {
  Shared& d = g_devices[device];
  if (!d.wanted.load()) return false;
  // An audio server that was ended did not stop its devices.
  int32_t status;
  const int32_t pid = d.pid;
  if (pid && idroid::proc::ended(pid, &status)) {
    shm::Hold hold(d.lock);
    if (d.pid == pid) want(d, false);
  }
  return d.wanted.load();
}
void wait_wanted(Device device, bool now) {
  while (wanted(device) == now) shm::wait(&g_devices[device].wanted, now, -1);
}

void told(Device device, bool running) {
  g_devices[device].running.store(running);
  shm::futex_wake_all(&g_devices[device].running);
}

}  // namespace idw::ikernel::audio
