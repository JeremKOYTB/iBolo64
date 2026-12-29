// SPDX-License-Identifier: GPL-3.0-or-later

#include "wrappers/translation_store.h"

#include <cpuid.h>

#include <cstring>
#include <initializer_list>
#include <string>

#include "base/log.h"

namespace idw::translation_store {
namespace {

void add(uint64_t* sum, const void* data, size_t size) {
  const auto* p = static_cast<const uint8_t*>(data);
  for (; size; p += 8, size -= size < 8 ? size : 8) {
    uint64_t word = 0;
    memcpy(&word, p, size < 8 ? size : 8);
    *sum = (*sum ^ word) * 0x9E3779B97F4A7C15;
    *sum ^= *sum >> 32;
  }
}

bool add_program(uint64_t* sum) {
  wchar_t path[MAX_PATH * 4];
  if (!GetModuleFileNameW(nullptr, path, static_cast<DWORD>(sizeof path / sizeof *path))) return false;
  const HANDLE file = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr);
  LARGE_INTEGER size{};
  const HANDLE section = file == INVALID_HANDLE_VALUE || !GetFileSizeEx(file, &size)
                             ? nullptr : CreateFileMappingW(file, nullptr, PAGE_READONLY, 0, 0, nullptr);
  const void* view = section ? MapViewOfFile(section, FILE_MAP_READ, 0, 0, 0) : nullptr;
  if (view) {
    add(sum, view, static_cast<size_t>(size.QuadPart));
    UnmapViewOfFile(view);
  }
  if (section) CloseHandle(section);
  if (file != INVALID_HANDLE_VALUE) CloseHandle(file);
  const HMODULE at = GetModuleHandleW(nullptr);
  add(sum, &at, sizeof at);
  return view != nullptr;
}

void add_processor(uint64_t* sum) {
  for (const unsigned leaf : {0u, 1u, 7u, 0x80000001u}) {
    unsigned r[4] = {};
    __cpuid_count(leaf, 0, r[0], r[1], r[2], r[3]);
    if (leaf == 1) r[1] = 0;  // which core this is
    add(sum, r, sizeof r);
  }
}

bool read_first(const wchar_t* path, uint64_t guest_code, std::vector<uint64_t>* first) {
  constexpr LONGLONG kMost = 64 << 20;
  const HANDLE file = CreateFileW((std::wstring(path) + L".first").c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr);
  if (file == INVALID_HANDLE_VALUE) return false;
  LARGE_INTEGER size{};
  uint64_t code = 0;
  DWORD done = 0;
  bool good = GetFileSizeEx(file, &size) && size.QuadPart > 8 && size.QuadPart <= kMost && size.QuadPart % 8 == 0 &&
              ReadFile(file, &code, sizeof code, &done, nullptr) && code == guest_code;
  if (good) {
    first->resize(static_cast<size_t>(size.QuadPart / 8 - 1));
    const auto bytes = static_cast<DWORD>(size.QuadPart - 8);
    good = ReadFile(file, first->data(), bytes, &done, nullptr) && done == bytes;
    if (!good) first->clear();
  }
  CloseHandle(file);
  return good;
}

}  // namespace

HANDLE open(const wchar_t* path, uint64_t guest_code, uint64_t* key, std::vector<uint64_t>* first) {
  uint64_t sum = guest_code;
  if (!guest_code || !add_program(&sum)) return nullptr;
  add_processor(&sum);
  if (first && read_first(path, guest_code, first)) add(&sum, first->data(), first->size() * sizeof(uint64_t));
  *key = sum;
  const HANDLE file = CreateFileW(path, GENERIC_READ | GENERIC_WRITE | GENERIC_EXECUTE, 0, nullptr, OPEN_ALWAYS, 0, nullptr);
  if (file != INVALID_HANDLE_VALUE) return file;
  logf("ikernel: translations are not kept (error %lu)", GetLastError());
  return nullptr;
}

}  // namespace idw::translation_store
