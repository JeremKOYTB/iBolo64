// SPDX-License-Identifier: GPL-3.0-or-later

// Maps an arm64 Mach-O executable and dyld into the guest range and builds the stack.
#pragma once
#include <cstdint>
#include <string>
#include <vector>

namespace idw::loader {

struct Image {
  uint64_t header = 0;
  uint64_t entry = 0;
  uint64_t end = 0;  // one past the last segment
  uint64_t all_image_info = 0, all_image_info_size = 0;  // dyld's record for debuggers
  bool needs_dyld = false;
};

enum class Kind { kExecutable, kDylinker };

// dyld goes to a free place at or above `lowest`; an executable that allows it is moved by
// a random distance. Signed programs of a session have a place each (GuestCpu::place_of_program). Returns 0 or a Darwin errno.
int map_image(const std::wstring& host_path, Kind kind, uint64_t lowest, Image* out);

inline constexpr uint64_t kStackSize = 8ull << 20;
inline constexpr uint64_t kStackTop = 0x170000000ull;

// Lays out argc, argv, envp and apple[] as XNU does; executable_path comes first in
// apple[]. Returns the initial sp, 0 on failure.
uint64_t build_stack(const Image& image, const std::string& exec_path, const std::vector<std::string>& argv,
                     const std::vector<std::string>& envp, const std::vector<std::string>& apple);

// The rest of apple[] for a program that dyld starts.
// A file as stat() reports it.
struct FileId {
  int32_t device = 0;
  uint64_t inode = 0;
};
std::vector<std::string> apple_strings(const FileId& executable, const FileId& cache, uint32_t thread_port);

}  // namespace idw::loader
