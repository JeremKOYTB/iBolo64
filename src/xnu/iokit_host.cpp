// SPDX-License-Identifier: GPL-3.0-or-later

#include "iokit_host.h"

#define _CRT_RAND_S
#include <stdlib.h>
#include <windows.h>

#include <cerrno>
#include <cstring>

#include "ikernel/futex.h"
#include "ikernel/path.h"
#include "kernel/aks.h"
#include "kernel/device_id.h"
#include "kernel/iokit.h"
#include "signals.h"

namespace idroid::host {

std::vector<uint8_t> system_file(const char* guest_path) {
  std::vector<uint8_t> out;
  idw::ikernel::path::Resolved r;
  if (idw::ikernel::path::resolve(guest_path, true, &r)) return out;
  const HANDLE file = CreateFileW(r.host.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING, 0, nullptr);
  LARGE_INTEGER size;
  if (file == INVALID_HANDLE_VALUE) return out;
  if (GetFileSizeEx(file, &size) && size.QuadPart < 64 << 20) {
    out.resize(static_cast<size_t>(size.QuadPart));
    DWORD done;
    if (!ReadFile(file, out.data(), static_cast<DWORD>(out.size()), &done, nullptr) || done != out.size()) out.clear();
  }
  CloseHandle(file);
  return out;
}

void data_volume(uint64_t* size, uint64_t* free) {
  idw::ikernel::path::Resolved r;
  ULARGE_INTEGER available, total;
  *size = *free = 0;
  if (idw::ikernel::path::resolve("/private/var", true, &r) || !GetDiskFreeSpaceExW(r.host.c_str(), &available, &total, nullptr))
    return;
  *size = total.QuadPart;
  *free = available.QuadPart;
}

bool load_key_store_key(KeyStoreKey& out) {
  static_assert(sizeof out == aks::kMasterKeySize);
  const std::wstring path = idw::ikernel::path::beside_root(L"aks.key");
  DWORD done = 0;
  HANDLE file = CreateFileW(path.c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr, CREATE_NEW, 0, nullptr);
  if (file != INVALID_HANDLE_VALUE) {
    const bool ok = aks::default_random(out, sizeof out) && WriteFile(file, out, sizeof out, &done, nullptr) &&
                    done == sizeof out && FlushFileBuffers(file);
    CloseHandle(file);
    if (!ok) DeleteFileW(path.c_str());
    return ok;
  }
  file = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr);
  if (file == INVALID_HANDLE_VALUE) return false;
  const bool ok = ReadFile(file, out, sizeof out, &done, nullptr) && done == sizeof out;
  CloseHandle(file);
  return ok && aks::is_nonzero_key(out);
}
void use_key_store_key(const KeyStoreKey& key) { aks::set_master_key(key); }

void raise_priority() { SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_ABOVE_NORMAL); }
void sleep_us(uint64_t us) { idw::ikernel::futex::sleep(static_cast<int64_t>(us * 1000)); }
int processors() { return static_cast<int>(GetActiveProcessorCount(ALL_PROCESSOR_GROUPS)); }

}  // namespace idroid::host

namespace idroid {

char g_exe_path[1024];

int create_host_thread(pthread_t*, const pthread_attr_t*, void* (*main)(void*), void* argument) {
  return start_kernel_thread(main, argument) ? 0 : EAGAIN;
}

bool aks::default_random(uint8_t* to, size_t size) {
  for (size_t i = 0; i < size; i += 4) {
    unsigned word;
    if (rand_s(&word)) return false;
    memcpy(to + i, &word, size - i < 4 ? size - i : 4);
  }
  return true;
}

// The device's own numbers are those the registry was made with.
namespace device_id {
bool active() { return false; }
bool read_failed() { return false; }
const char* serial(bool, bool) { return ""; }
const char* mlb() { return ""; }
const char* uuid_str(bool) { return ""; }
uint64_t ecid() { return 0; }
const uint8_t* mac_wifi() {
  static constexpr uint8_t kAddress[6] = {0x02, 0x00, 0x00, 0x1D, 0x20, 0x01};
  return kAddress;
}
const uint8_t* mac_bt() { return mac_wifi(); }
const uint8_t* mac_eth() { return mac_wifi(); }
}  // namespace device_id

}  // namespace idroid
