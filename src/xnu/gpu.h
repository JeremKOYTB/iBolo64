// SPDX-License-Identifier: GPL-3.0-or-later

// The accelerator service that Metal finds, with the names of iDroid's kernel/gpu.h: the calls of
// reims-vgpu's guest driver go through a pipe to the session's first process, which holds the
// graphics device (wrappers/gpu_host.h).
#pragma once
#include <cstdint>
#include <span>
#include <string>
#include <vector>

#include "kernel/gpu_link.h"

namespace idroid::gpu {

inline constexpr char kServiceClass[] = "IOAcceleratorES";
inline constexpr uint32_t kBundleClient = 0x52474658, kEventClient = 0x52475345;
inline constexpr uint64_t kEventPortTag = 1ull << 63;

// The device as its host describes it. The handles are the first process's.
struct Device {
  std::wstring pipe;
  std::vector<uint8_t> record;
  void* region;
  void* surface_ram;  // null: none
  uint64_t surface_ram_size;
  bool camera = false;  // is there one? Its service needs the device
};
// In every process; the first one gives the device, or null for a system that draws with the
// processor.
void init(const Device* device);
// In the first process, before launchd: has CoreVideo lay out its rows as the device needs them.
void write_corevideo_alignment();
// A cloned process has no client, no connections and no window on the region.
void reset_after_fork();

bool present();
inline bool has_host() { return present(); }
// Programs that find no accelerator.
bool kept_from(const char* program);
bool set_camera(bool there);  // for programs that start from now on; what it was
bool kept_from_here();
// What every program's environment gets where there is a device: features of QuartzCore and
// RenderBox that the driver does not have.
std::span<const char* const> environment();
bool pci_ids(uint32_t* vendor, uint32_t* device);

// The accelerator's user clients. Results are IOReturns.
int32_t open(uint32_t type);
void close(uint32_t type);
int32_t method(uint32_t type, uint32_t selector, std::span<const uint64_t> in, const std::string& struct_in,
               uint64_t struct_out_max, std::span<uint64_t> out, std::vector<uint8_t>& struct_out);
int32_t trap(uint32_t type, uint32_t index, const uint64_t* arguments);

// Shared events between processes: a port has a name of the host's.
uint64_t event_port_open();  // 0: none
int32_t event_method(uint64_t name, uint32_t selector, std::span<const uint64_t> in, std::span<uint64_t> out);
void event_port_gone(uint64_t name);  // may be called with the IPC tables locked
bool event_wait(uint64_t name, uint64_t value, uint32_t timeout_ms);
void event_signal(uint64_t name, uint64_t value);

// The display (kernel/gpu_link.h: kPresent, kSwap). The host tells no times of the pictures.
using Shown = gpulink::Shown;
inline int shown(int*, Shown*, int, uint32_t, unsigned) { return -2; }
inline void frame_thread(bool = false) {}
bool present_surface(uint32_t surface, bool* copied = nullptr, uint64_t since_ns = 0, uint64_t period_ns = 0,
                     uint32_t swap = 0, uint64_t not_before_ns = 0);
gpulink::SwapResult swap_surface(uint32_t surface, uint64_t since_ns, uint64_t period_ns, uint64_t wait_name,
                                 uint64_t wait_value, uint32_t timeout_ms, uint64_t signal_name, uint64_t signal_value,
                                 uint32_t swap = 0, uint64_t not_before_ns = 0);

// Surfaces the device uses in place, in one section of the first process's: 0 where there is none.
uint64_t surface_ram(uint64_t* size);
void surface_lock(uint32_t id, bool read_only);
void surface_publish(uint32_t id);
bool surface_client_gone(uint64_t client);
// Bit i: no block of the device's names the pages of ids[i] any more.
uint32_t released_surfaces(std::span<const uint32_t> ids);
// What IOSurface aligns rows to; 64 without a device.
uint32_t surface_row_alignment();

}  // namespace idroid::gpu
