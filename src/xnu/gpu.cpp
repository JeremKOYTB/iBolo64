// SPDX-License-Identifier: GPL-3.0-or-later
//
// Follows iDroid's kernel/gpu.cpp (GPL-3.0-or-later).

#include "gpu.h"

#include <windows.h>

#include <algorithm>
#include <atomic>
#include <cstring>
#include <initializer_list>
#include <mutex>
#include <new>
#include <string_view>

#include "base/log.h"
#include "base/world.h"
#include "ikernel/path.h"
#include "iokit_host.h"
#include "kernel/iosurface.h"
#include "lock.h"
#include "memobj.h"
#include "shm.h"
#include "vm.h"

namespace idroid::gpu {
namespace {

namespace space = idw::guest_space;
namespace world = idw::world;

using idw::logf;

constexpr int32_t kIOReturnBadArgument = static_cast<int32_t>(0xE00002C2);
constexpr int32_t kIOReturnUnsupported = static_cast<int32_t>(0xE00002C7);
constexpr int32_t kIOReturnNoMemory = static_cast<int32_t>(0xE00002BD);
constexpr int32_t kIOReturnNotOpen = static_cast<int32_t>(0xE00002CD);
constexpr int32_t kIOReturnNotReady = static_cast<int32_t>(0xE00002D8);
constexpr int32_t kIOReturnAborted = static_cast<int32_t>(0xE00002EB);

// Apple's own client of the device (IOGPUDeviceCreateWithOptions).
constexpr uint32_t kIOGPUDeviceClient = 1, kIOGPUCommandClient = 5;
constexpr uint32_t kIOGPUSelConfig = 0, kIOGPUSelDeviceInfo = 2;
constexpr uint32_t kIOGPUConfigSize = 0x40, kIOGPUDeviceInfoSize = 0x218, kIOGPUConfigSharedMemory = 0x20;
constexpr uint32_t kIOGPUTrapBackgroundAppRole = 13;

// The driver's (reims-vgpu's guest/kext/src/RgfxUserClientABI.hpp).
constexpr uint32_t kSelOpenContext = 0x100, kSelWaitCompletions = 0x107, kSelSurfaceBlock = 0x109;
constexpr uint32_t kWireVersion = 3;
constexpr uint64_t kAllocationsOffset = 4ull << 20;

struct Record {
  uint32_t magic, wire_version;
  uint64_t region_size, features, taken;
  uint32_t features_ext, device_info_size, video_caps_size, reserved;
};
constexpr uint32_t kRecordMagic = 0x56444749;
// In the device info that follows it (reims_graphics_wire.h).
constexpr uint32_t kDeviceInfoVersion = 3;
constexpr size_t kInfoRowAlignmentAt = 0x454, kInfoArchNameAt = 0x558, kInfoArchNameLenAt = 8, kInfoArchNameMax = 64;

constexpr uint32_t kRowsLeast = 64, kRowsMost = 4096;
// The names of the two sections among the shared objects.
constexpr uint64_t kRegionObject = 1ull << 63 | 1;

struct Shared {
  bool present;
  std::atomic<bool> camera;
  wchar_t pipe[64];
  uint64_t region, surface_ram;  // handles of the first process
  uint64_t region_size, surface_ram_size;
  uint32_t row_alignment, vendor, device;
  // Event ports that went and that the host has not heard of.
  shm::Lock gone_lock;
  uint32_t gone_count;
  uint64_t gone[512];
};
Shared* g_shared;

struct Link {
  HANDLE pipe, done, stop;
};

// Of this process's client; each lock is held over no wait but g_connect_lock.
Mutex g_lock, g_connect_lock, g_plain_lock;
uint64_t g_client, g_key;
std::vector<Link> g_idle, g_busy, g_connecting;
uint32_t g_generation;
int g_opens;
uint64_t g_window;
// A connection of no client's, kept for the next call.
std::vector<Link> g_plain;
Link g_display;  // of the thread that shows swaps

bool dial(Link* out) {
  Link link{};
  for (;;) {
    link.pipe = CreateFileW(g_shared->pipe, GENERIC_READ | GENERIC_WRITE, 0, nullptr, OPEN_EXISTING, FILE_FLAG_OVERLAPPED, nullptr);
    if (link.pipe != INVALID_HANDLE_VALUE) break;
    if (GetLastError() != ERROR_PIPE_BUSY) return false;
    world::Blocking blocking;
    WaitNamedPipeW(g_shared->pipe, 1000);
  }
  DWORD mode = PIPE_READMODE_MESSAGE;
  SetNamedPipeHandleState(link.pipe, &mode, nullptr, nullptr);
  link.done = CreateEventW(nullptr, TRUE, FALSE, nullptr);
  link.stop = CreateEventW(nullptr, TRUE, FALSE, nullptr);
  *out = link;
  return true;
}
void hang_up(const Link& link) {
  CloseHandle(link.pipe);
  CloseHandle(link.done);
  CloseHandle(link.stop);
}

// One request and its reply, whose bytes past its header land in `bytes`.
bool exchange(const Link& link, const gpulink::Request& rq, const void* struct_in, gpulink::Reply& rp,
              std::vector<uint8_t>& bytes, bool* submitted = nullptr) {
  static thread_local std::vector<uint8_t> packet, answer;
  packet.resize(sizeof rq + rq.struct_in_size);
  memcpy(packet.data(), &rq, sizeof rq);
  if (rq.struct_in_size) memcpy(packet.data() + sizeof rq, struct_in, rq.struct_in_size);
  answer.resize(sizeof rp + (rq.struct_out_max <= 256 ? 256 : gpulink::kStructMax));
  OVERLAPPED call{};
  call.hEvent = link.done;
  DWORD got = 0;
  bool ok = TransactNamedPipe(link.pipe, packet.data(), static_cast<DWORD>(packet.size()), answer.data(),
                              static_cast<DWORD>(answer.size()), &got, &call);
  if (!ok) {
    if (GetLastError() != ERROR_IO_PENDING) return false;
    {
      world::Blocking blocking;
      const HANDLE either[] = {link.done, link.stop};
      if (WaitForMultipleObjects(2, either, FALSE, INFINITE) != WAIT_OBJECT_0) CancelIoEx(link.pipe, &call);
      ok = GetOverlappedResult(link.pipe, &call, &got, TRUE);
    }
  }
  if (submitted) *submitted = true;
  if (!ok || got < sizeof rp) return false;
  memcpy(&rp, answer.data(), sizeof rp);
  if (sizeof rp + rp.struct_out_size != got || rp.scalars_out > gpulink::kScalars) return false;
  bytes.assign(answer.begin() + sizeof rp, answer.begin() + got);
  return true;
}

gpulink::Request request(gpulink::Op op, std::span<const uint64_t> in = {}) {
  gpulink::Request rq{};
  rq.magic = gpulink::kMagic;
  rq.op = op;
  rq.scalars_in = static_cast<uint32_t>(in.size());
  std::copy(in.begin(), in.end(), rq.in);
  return rq;
}

void remove(std::vector<Link>& links, const Link& link) {
  std::erase_if(links, [&](const Link& l) { return l.pipe == link.pipe; });
}

enum class Taken { kYes, kClosed, kNoHost };
// A connection of this process's client for one call; the first one opens the client.
Taken take_connection(Link* out, uint32_t* generation, uint64_t* owner) {
  const auto idle = [&] {
    if (g_idle.empty()) return false;
    *out = g_idle.back();
    g_idle.pop_back();
    g_busy.push_back(*out);
    *owner = g_client;
    return true;
  };
  {
    std::lock_guard hold(g_lock);
    if (!g_opens) return Taken::kClosed;
    *generation = g_generation;
    if (idle()) return Taken::kYes;
  }
  std::lock_guard making(g_connect_lock);
  gpulink::Request rq = request(gpulink::kOpen);
  {
    std::lock_guard hold(g_lock);
    if (*generation != g_generation) return Taken::kClosed;
    if (idle()) return Taken::kYes;
    if (g_client) {
      rq.op = gpulink::kAttach;
      rq.client = g_client;
      rq.key = g_key;
    }
  }
  Link link;
  if (!dial(&link)) return Taken::kNoHost;
  {
    std::lock_guard hold(g_lock);
    if (*generation != g_generation) {
      hang_up(link);
      return Taken::kClosed;
    }
    g_connecting.push_back(link);
  }
  gpulink::Reply rp{};
  std::vector<uint8_t> bytes;
  const bool answered = exchange(link, rq, nullptr, rp, bytes) && rp.result == 0;
  std::lock_guard hold(g_lock);
  remove(g_connecting, link);
  if (!answered || *generation != g_generation) {
    hang_up(link);
    return answered ? Taken::kClosed : Taken::kNoHost;
  }
  if (!g_client) {
    g_client = rp.client;
    g_key = rp.key;
  }
  g_busy.push_back(link);
  *owner = g_client;
  *out = link;
  return Taken::kYes;
}
void give_connection(const Link& link, uint32_t generation, bool good) {
  std::lock_guard hold(g_lock);
  remove(g_busy, link);
  if (good && generation == g_generation) g_idle.push_back(link);
  else hang_up(link);
}

// g_lock held. The calls in flight are let go, and close their connections themselves.
void end_client() {
  for (const Link& link : g_idle) hang_up(link);
  g_idle.clear();
  for (const Link& link : g_busy) SetEvent(link.stop);
  for (const Link& link : g_connecting) SetEvent(link.stop);
  g_client = g_key = 0;
  ++g_generation;
}

// Requests of no client's. kIOReturnNotReady: the host is gone.
int32_t plain_call(const Link& link, gpulink::Op op, std::span<const uint64_t> in, uint64_t* out0 = nullptr) {
  gpulink::Reply rp{};
  std::vector<uint8_t> bytes;
  if (!exchange(link, request(op, in), nullptr, rp, bytes)) return kIOReturnNotReady;
  if (out0) *out0 = rp.out[0];
  return rp.result;
}
int32_t any_call(gpulink::Op op, std::span<const uint64_t> in, uint64_t* out0 = nullptr) {
  if (!present()) return kIOReturnUnsupported;
  Link link{};
  {
    std::lock_guard hold(g_plain_lock);
    if (!g_plain.empty()) {
      link = g_plain.back();
      g_plain.pop_back();
    }
  }
  if (!link.pipe && !dial(&link)) return kIOReturnNotReady;
  const int32_t r = plain_call(link, op, in, out0);
  std::lock_guard hold(g_plain_lock);
  if (r != kIOReturnNotReady && g_plain.empty()) g_plain.push_back(link);
  else hang_up(link);
  return r;
}
int32_t display_call(gpulink::Op op, std::initializer_list<uint64_t> in, uint64_t* out0 = nullptr) {
  if (!present()) return kIOReturnUnsupported;
  if (!g_display.pipe && !dial(&g_display)) return kIOReturnNotReady;
  const int32_t r = plain_call(g_display, op, {in.begin(), in.size()}, out0);
  if (r == kIOReturnNotReady) {  // or the port names no event
    hang_up(g_display);
    g_display = {};
  }
  return r;
}

void tell_gone_ports() {
  std::vector<uint64_t> names;
  {
    shm::Hold hold(g_shared->gone_lock);
    if (!g_shared->gone_count) return;
    names.assign(g_shared->gone, g_shared->gone + g_shared->gone_count);
    g_shared->gone_count = 0;
  }
  for (const uint64_t name : names) any_call(gpulink::kEventUnname, {&name, 1});
}

// The whole region in the guest's address space. The part before the allocations, with the
// control ring, stays out of its reach.
uint64_t map_region() {
  constexpr uint32_t kAnywhere = 1;
  const uint64_t size = g_shared->region_size;
  const HANDLE keeper = memobj::open_keeper();
  HANDLE section = nullptr;
  if (!keeper) return 0;
  if (!DuplicateHandle(keeper, reinterpret_cast<HANDLE>(g_shared->region), GetCurrentProcess(), &section, 0, FALSE,
                       DUPLICATE_SAME_ACCESS))
    section = nullptr;
  CloseHandle(keeper);
  uint64_t address = 0;
  if (!section) return 0;
  if (vm::map_anon(&address, size, 0, kAnywhere, 0)) address = 0;
  if (address && (!space::map_object(address, size, space::kRead | space::kWrite, {section, 0, size, kRegionObject}, false) ||
                  !space::protect(address, kAllocationsOffset, space::kNone))) {
    vm::deallocate(address, size);
    address = 0;
  }
  CloseHandle(section);
  if (!address) logf("ikernel: cannot map the GPU's region (error %lu)", GetLastError());
  return address;
}

int32_t client_call(gpulink::Op op, uint32_t selector, std::span<const uint64_t> in, const std::string& struct_in,
                    uint64_t struct_out_max, std::span<uint64_t> out, std::vector<uint8_t>& struct_out,
                    uint64_t* unconfirmed = nullptr) {
  if (in.size() > gpulink::kScalars || out.size() > gpulink::kScalars || struct_in.size() > gpulink::kStructMax)
    return kIOReturnBadArgument;
  uint32_t generation = 0;
  uint64_t owner = 0;
  Link link{};
  switch (take_connection(&link, &generation, &owner)) {
    case Taken::kClosed: return kIOReturnNotOpen;
    case Taken::kNoHost: return kIOReturnNotReady;
    case Taken::kYes: break;
  }
  gpulink::Request rq = request(op, in);
  rq.selector = selector;
  rq.scalars_out = static_cast<uint32_t>(out.size());
  rq.struct_in_size = static_cast<uint32_t>(struct_in.size());
  rq.struct_out_max = struct_out_max;
  gpulink::Reply rp{};
  bool submitted = false;
  const bool answered = exchange(link, rq, struct_in.data(), rp, struct_out, &submitted);
  if (unconfirmed && submitted && (!answered || rp.result == kIOReturnAborted)) *unconfirmed = owner;
  give_connection(link, generation, answered);
  if (!answered) {
    struct_out.clear();
    return selector == kSelWaitCompletions ? kIOReturnNotOpen : kIOReturnAborted;
  }
  std::copy_n(rp.out, out.size(), out.begin());
  if (struct_out.size() > struct_out_max) struct_out.resize(struct_out_max);
  if (rp.result || op != gpulink::kMethod || selector != kSelOpenContext) return rp.result;
  std::lock_guard hold(g_lock);
  if (generation != g_generation) return kIOReturnNotOpen;
  if (!g_window) g_window = map_region();
  if (!g_window) return kIOReturnNoMemory;
  if (out.size() > 4) {
    out[3] = g_window;
    out[4] = g_shared->region_size;
  }
  return 0;
}

// "vulkan_VENDOR_DEVICE_...", in hexadecimal.
void parse_ids(const uint8_t* info) {
  char name[kInfoArchNameMax + 1] = {};
  uint32_t length;
  memcpy(&length, info + kInfoArchNameLenAt, sizeof length);
  memcpy(name, info + kInfoArchNameAt, std::min<size_t>(length, kInfoArchNameMax));
  if (sscanf(name, "vulkan_%x_%x", &g_shared->vendor, &g_shared->device) != 2) g_shared->vendor = g_shared->device = 0;
}

}  // namespace

void init(const Device* device) {
  shm::root(g_shared);
  if (!device) return;
  Record r{};
  const std::vector<uint8_t>& bytes = device->record;
  if (bytes.size() >= sizeof r) memcpy(&r, bytes.data(), sizeof r);
  if (r.magic != kRecordMagic || r.wire_version != kWireVersion || bytes.size() < sizeof r + r.device_info_size ||
      r.device_info_size < kInfoArchNameAt + kInfoArchNameMax || device->pipe.size() >= std::size(g_shared->pipe)) {
    logf("ikernel: the GPU's host gave no device this kernel knows");
    return;
  }
  const uint8_t* const info = bytes.data() + sizeof r;
  uint32_t version, rows;
  memcpy(&version, info, sizeof version);
  memcpy(&rows, info + kInfoRowAlignmentAt, sizeof rows);
  const bool usable = version == kDeviceInfoVersion && rows > kRowsLeast && rows <= kRowsMost && !(rows & (rows - 1));
  g_shared->row_alignment = usable ? rows : kRowsLeast;
  if (version == kDeviceInfoVersion) parse_ids(info);
  wcscpy(g_shared->pipe, device->pipe.c_str());
  g_shared->region = reinterpret_cast<uint64_t>(device->region);
  g_shared->region_size = r.region_size;
  g_shared->surface_ram = reinterpret_cast<uint64_t>(device->surface_ram);
  g_shared->surface_ram_size = device->surface_ram_size;
  g_shared->camera.store(device->camera);
  g_shared->present = true;
}

void write_corevideo_alignment() {
  if (!present()) return;
  idw::ikernel::path::Resolved file;
  if (idw::ikernel::path::resolve("/private/var/preferences/com.apple.corevideo.plist", true, &file)) return;
  char text[512];
  const int size = snprintf(text, sizeof text,
                            "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n"
                            "<!DOCTYPE plist PUBLIC \"-//Apple//DTD PLIST 1.0//EN\" "
                            "\"http://www.apple.com/DTDs/PropertyList-1.0.dtd\">\n"
                            "<plist version=\"1.0\">\n<dict>\n"
                            "\t<key>corevideo_minimum_alignment</key>\n\t<integer>%u</integer>\n"
                            "</dict>\n</plist>\n",
                            g_shared->row_alignment);
  const HANDLE out = CreateFileW(file.host.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, 0, nullptr);
  DWORD done = 0;
  if (out == INVALID_HANDLE_VALUE || !WriteFile(out, text, static_cast<DWORD>(size), &done, nullptr))
    logf("ikernel: cannot write CoreVideo's preferences (error %lu)", GetLastError());
  if (out != INVALID_HANDLE_VALUE) CloseHandle(out);
}

void reset_after_fork() {
  // The parent's handles are not inherited.
  for (Mutex* lock : {&g_lock, &g_connect_lock, &g_plain_lock}) new (lock) Mutex();
  for (auto* links : {&g_idle, &g_busy, &g_connecting, &g_plain}) links->clear();
  g_display = {};
  g_client = g_key = 0;
  g_opens = 0;
  if (g_window) vm::deallocate(g_window, g_shared->region_size);
  g_window = 0;
}

bool present() { return g_shared && g_shared->present; }
bool set_camera(bool there) { return g_shared->camera.exchange(there); }
bool kept_from(const char* program) { return !g_shared->camera.load() && !strcmp(program, "cameracaptured"); }
bool kept_from_here() {
  const char* const base = strrchr(g_exe_path, '/');
  return kept_from(base ? base + 1 : g_exe_path);
}
std::span<const char* const> environment() {
  static constexpr const char* kSettings[] = {
      "CA_DISABLE_PRECOMPILED_PIPELINES=1", "CA_DISABLE_COMPRESSED_CG_IMAGES=1", "RB_DISABLE_GPU=1",
      "CA_DISABLE_COMPUTE_BLUR=1", "CA_DISABLE_BACKDROP_COMPUTE=1", "CA_DISABLE_COMPUTE_COPY_BASE_MIP=1",
      "CA_DISABLE_COMPUTE_DOWNSAMPLE_BLUR=1", "CA_VIBRANT_CLAMP_LIMIT=1"};
  if (!present()) return {};
  return kSettings;
}
bool pci_ids(uint32_t* vendor, uint32_t* device) {
  if (!present() || !g_shared->vendor) return false;
  *vendor = g_shared->vendor;
  *device = g_shared->device;
  return true;
}

int32_t open(uint32_t type) {
  if (!present()) return kIOReturnUnsupported;
  if (type == kBundleClient) {
    std::lock_guard hold(g_lock);
    ++g_opens;
    return 0;
  }
  const uint32_t client = type & 0xFFFF;
  return client == kIOGPUDeviceClient || client == kIOGPUCommandClient ? 0 : kIOReturnUnsupported;
}

void close(uint32_t type) {
  if (type != kBundleClient) return;
  std::lock_guard hold(g_lock);
  if (!g_opens || --g_opens) return;
  end_client();
  if (g_window) vm::deallocate(g_window, g_shared->region_size);
  g_window = 0;
}

int32_t method(uint32_t type, uint32_t selector, std::span<const uint64_t> in, const std::string& struct_in,
               uint64_t struct_out_max, std::span<uint64_t> out, std::vector<uint8_t>& struct_out) {
  struct_out.clear();
  if (!present()) return kIOReturnUnsupported;
  if (type != kBundleClient) {
    if (!in.empty() || !out.empty() || !struct_in.empty()) return kIOReturnUnsupported;
    if (selector == kIOGPUSelDeviceInfo && struct_out_max == kIOGPUDeviceInfoSize) {
      struct_out.assign(kIOGPUDeviceInfoSize, 0);
      return 0;
    }
    if (selector == kIOGPUSelConfig && struct_out_max == kIOGPUConfigSize) {
      struct_out.assign(kIOGPUConfigSize, 0);
      memcpy(struct_out.data() + kIOGPUConfigSharedMemory, &g_shared->region_size, 8);
      return 0;
    }
    return kIOReturnUnsupported;
  }
  if (selector != kSelSurfaceBlock || in.size() != 6)
    return client_call(gpulink::kMethod, selector, in, struct_in, struct_out_max, out, struct_out);
  // A surface's block in place (base, length, size, 1, surface, cacheable): the host also hears
  // where the pixels are in the surface RAM. The driver copies a surface that is not there.
  const uint32_t surface = static_cast<uint32_t>(in[4]);
  uint64_t more[8], client = 0;
  std::copy(in.begin(), in.end(), more);
  if (!iosurface::pages_for_gpu(surface, in[0], in[1], &more[6], &more[7])) return kIOReturnUnsupported;
  const int32_t r = client_call(gpulink::kMethod, selector, more, struct_in, struct_out_max, out, struct_out, &client);
  iosurface::registration_done(surface, client);
  return r;
}

int32_t trap(uint32_t type, uint32_t index, const uint64_t*) {
  return present() && (type & 0xFFFF) == kIOGPUDeviceClient && index == kIOGPUTrapBackgroundAppRole ? 0 : kIOReturnUnsupported;
}

uint64_t event_port_open() {
  if (!present()) return 0;
  tell_gone_ports();
  uint64_t name = 0;
  return any_call(gpulink::kEventPort, {}, &name) == 0 ? name : 0;
}
int32_t event_method(uint64_t name, uint32_t selector, std::span<const uint64_t> in, std::span<uint64_t> out) {
  constexpr uint32_t kExport = 10, kImport = 11;
  if (!present()) return kIOReturnUnsupported;
  const bool exporting = selector == kExport;
  if ((!exporting && selector != kImport) || in.size() != 3 || out.size() != (exporting ? 1u : 2u)) return kIOReturnUnsupported;
  tell_gone_ports();
  std::vector<uint8_t> none;
  const uint64_t arguments[] = {name, in[0], in[1], in[2]};
  const int32_t r = client_call(exporting ? gpulink::kEventExport : gpulink::kEventImport, 0, arguments, {}, 0, out, none);
  return r == kIOReturnNotOpen ? kIOReturnBadArgument : r;
}
void event_port_gone(uint64_t name) {
  shm::Hold hold(g_shared->gone_lock);
  if (g_shared->gone_count < std::size(g_shared->gone)) g_shared->gone[g_shared->gone_count++] = name;
}
bool event_wait(uint64_t name, uint64_t value, uint32_t timeout_ms) {
  return display_call(gpulink::kEventWait, {name, value, timeout_ms}) == 0;
}
void event_signal(uint64_t name, uint64_t value) { display_call(gpulink::kEventSignal, {name, value}); }

bool present_surface(uint32_t surface, bool* copied, uint64_t since_ns, uint64_t period_ns, uint32_t swap,
                     uint64_t not_before_ns) {
  uint64_t out = 0;
  const bool ok = display_call(gpulink::kPresent, {surface, since_ns, period_ns, swap, not_before_ns}, &out) == 0;
  if (copied) *copied = ok && out == 1;
  return ok;
}
gpulink::SwapResult swap_surface(uint32_t surface, uint64_t since_ns, uint64_t period_ns, uint64_t wait_name,
                                 uint64_t wait_value, uint32_t timeout_ms, uint64_t signal_name, uint64_t signal_value,
                                 uint32_t swap, uint64_t not_before_ns) {
  uint64_t out = 0;
  const int32_t r = display_call(gpulink::kSwap, {surface, since_ns, period_ns, wait_name, wait_value, timeout_ms, signal_name,
                                                  signal_value, swap, not_before_ns}, &out);
  if (r == kIOReturnUnsupported) return gpulink::SwapResult::Separate;
  return gpulink::swap_reply(r == 0, out);
}

uint64_t surface_ram(uint64_t* size) {
  *size = present() ? g_shared->surface_ram_size : 0;
  return *size ? g_shared->surface_ram : 0;
}
void surface_lock(uint32_t id, bool read_only) {
  const uint64_t in[] = {id, read_only};
  any_call(gpulink::kSurfaceLock, in);
}
void surface_publish(uint32_t id) {
  const uint64_t in[] = {id};
  any_call(gpulink::kSurfacePublish, in);
}
bool surface_client_gone(uint64_t client) {
  uint64_t echoed = 0;
  return client && any_call(gpulink::kSurfaceClientGone, {&client, 1}, &echoed) == 0 && echoed == client;
}
uint32_t released_surfaces(std::span<const uint32_t> ids) {
  uint64_t out = 0, in[gpulink::kScalars];
  if (ids.empty() || ids.size() > gpulink::kScalars) return 0;
  std::copy(ids.begin(), ids.end(), in);
  if (any_call(gpulink::kSurfacePoll, {in, ids.size()}, &out) || out >> ids.size()) return 0;
  return static_cast<uint32_t>(out);
}
uint32_t surface_row_alignment() { return present() ? g_shared->row_alignment : kRowsLeast; }

}  // namespace idroid::gpu
