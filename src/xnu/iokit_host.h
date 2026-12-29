// SPDX-License-Identifier: GPL-3.0-or-later

// What iDroid's kernel/iokit.cpp needs of the host.
#pragma once
#include <pthread.h>

#include <atomic>
#include <cstdint>
#include <vector>

namespace idroid::host {

std::vector<uint8_t> system_file(const char* guest_path);  // empty: there is none
void data_volume(uint64_t* size, uint64_t* free);
void raise_priority();  // of the calling thread

// The key that everything in the keychain is wrapped with: in the file aks.key beside the root,
// outside of what the guest sees, made when there is none. False: it can be neither read nor made.
using KeyStoreKey = uint8_t[32];
bool load_key_store_key(KeyStoreKey& out);
// For this process.
void use_key_store_key(const KeyStoreKey& key);
void sleep_us(uint64_t us);
int processors();

}  // namespace idroid::host

namespace idroid {

extern char g_exe_path[1024];  // this process's program

namespace proc {
// What the disk moved. Not counted yet.
struct Transfers {
  std::atomic<uint64_t> reads, writes, read_bytes, written_bytes;
};
inline Transfers& transfers() {
  static Transfers none;
  return none;
}
}  // namespace proc

// Starts a thread of the kernel's own, already detached. 0 or an errno.
int create_host_thread(pthread_t*, const pthread_attr_t*, void* (*main)(void*), void* argument);

}  // namespace idroid
