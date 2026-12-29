// SPDX-License-Identifier: GPL-3.0-or-later

// The link between a running session and the command line (src/cli): a named pipe, whose name
// follows from the root, and which only the user who started the session can open.
//
// A message is its length and that many bytes. A request is words, each with a zero byte after it.
// An answer is kDone or kFailed and then a text or, for "shot", width, height and rows of BGRA.
#pragma once
#include <windows.h>

#include <cstdint>
#include <cwchar>
#include <string>

namespace idw::control_link {

inline constexpr char kDone = '+', kFailed = '-';
inline constexpr uint32_t kLongest = 64u << 20;

// Empty: there is no such directory.
inline std::wstring pipe_name(const wchar_t* root) {
  const HANDLE directory = CreateFileW(root, 0, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING,
                                       FILE_FLAG_BACKUP_SEMANTICS, nullptr);
  if (directory == INVALID_HANDLE_VALUE) return {};
  std::wstring path(32768, 0);
  const DWORD length = GetFinalPathNameByHandleW(directory, path.data(), static_cast<DWORD>(path.size()), FILE_NAME_NORMALIZED);
  CloseHandle(directory);
  if (!length || length >= path.size()) return {};
  path.resize(length);
  CharLowerBuffW(path.data(), length);
  uint64_t hash = 0xCBF29CE484222325;
  for (const wchar_t c : path) hash = (hash ^ c) * 0x100000001B3;
  wchar_t name[64];
  swprintf(name, 64, L"\\\\.\\pipe\\ikernel-control-%016llx", static_cast<unsigned long long>(hash));
  return name;
}

inline bool read_all(HANDLE pipe, void* to, uint32_t size) {
  for (auto* p = static_cast<char*>(to); size;) {
    DWORD done;
    if (!ReadFile(pipe, p, size, &done, nullptr) || !done) return false;
    p += done;
    size -= done;
  }
  return true;
}
inline bool write_all(HANDLE pipe, const void* from, uint32_t size) {
  for (auto* p = static_cast<const char*>(from); size;) {
    DWORD done;
    if (!WriteFile(pipe, p, size, &done, nullptr) || !done) return false;
    p += done;
    size -= done;
  }
  return true;
}
inline bool receive(HANDLE pipe, std::string* out) {
  uint32_t size;
  if (!read_all(pipe, &size, sizeof size) || size > kLongest) return false;
  out->resize(size);
  return read_all(pipe, out->data(), size);
}
inline bool send(HANDLE pipe, const std::string& message) {
  const uint32_t size = static_cast<uint32_t>(message.size());
  return size <= kLongest && write_all(pipe, &size, sizeof size) && write_all(pipe, message.data(), size);
}

}  // namespace idw::control_link