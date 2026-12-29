// SPDX-License-Identifier: GPL-3.0-or-later

#include "cli/translation_order.h"

#include <algorithm>
#include <cstdint>
#include <fstream>
#include <iterator>
#include <unordered_set>

namespace idw::translation_order {
namespace {

namespace fs = std::filesystem;

// Of the system libraries alone: other programs are elsewhere in another system.
constexpr uint64_t kAddress = (1ull << 56) - 1, kFirst = 0x180000000, kEnd = 0x280000000;

// What src/wrappers/block_recorder.cpp writes: the identity of the guest's code, then locations.
bool read(const fs::path& file, std::vector<uint64_t>* out) {
  std::ifstream in(file, std::ios::binary | std::ios::ate);
  if (!in) return false;
  out->resize(static_cast<size_t>(in.tellg()) / sizeof(uint64_t));
  in.seekg(0);
  in.read(reinterpret_cast<char*>(out->data()), static_cast<std::streamsize>(out->size() * sizeof(uint64_t)));
  return in && !out->empty();
}

}  // namespace

bool make(const fs::path& directory, const std::vector<std::wstring>& before, const fs::path& to, size_t* count,
          std::string* wrong) {
  std::error_code error;
  std::vector<fs::path> files;
  for (const auto& entry : fs::directory_iterator(directory, error))
    if (entry.path().extension() == L".blocks") files.push_back(entry.path());
  if (files.empty()) {
    *wrong = "nothing was recorded there";
    return false;
  }
  const auto rank = [&](const fs::path& file) { return std::find(before.begin(), before.end(), file.stem().wstring()) - before.begin(); };
  std::sort(files.begin(), files.end(), [&](const fs::path& a, const fs::path& b) {
    return rank(a) != rank(b) ? rank(a) < rank(b) : a < b;
  });

  std::vector<uint64_t> order{0}, recorded;
  std::unordered_set<uint64_t> seen;
  for (const fs::path& file : files) {
    if (!read(file, &recorded)) {
      *wrong = "a recording cannot be read";
      return false;
    }
    if (order[0] && order[0] != recorded[0]) {
      *wrong = "the recordings are of different systems";
      return false;
    }
    order[0] = recorded[0];
    for (size_t i = 1; i < recorded.size() && recorded[i]; ++i) {
      const uint64_t address = recorded[i] & kAddress;
      if (address >= kFirst && address < kEnd && seen.insert(recorded[i]).second) order.push_back(recorded[i]);
    }
  }
  std::ofstream out(to, std::ios::binary | std::ios::trunc);
  out.write(reinterpret_cast<const char*>(order.data()), static_cast<std::streamsize>(order.size() * sizeof(uint64_t)));
  if (!out.flush()) {
    *wrong = "the order cannot be written";
    return false;
  }
  *count = order.size() - 1;
  return true;
}

}  // namespace idw::translation_order
