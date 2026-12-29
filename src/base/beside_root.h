// SPDX-License-Identifier: GPL-3.0-or-later

// Settings of a system: small files of one line, beside its root.
#pragma once
#include <windows.h>

#include <cstdio>
#include <string>

namespace idw::beside_root {

inline std::wstring file(std::wstring root, const wchar_t* name) {
  while (!root.empty() && (root.back() == L'\\' || root.back() == L'/')) root.pop_back();
  const size_t cut = root.find_last_of(L"\\/");
  return (cut == std::wstring::npos ? L"" : root.substr(0, cut + 1)) + name;
}
// Empty when there is none.
inline std::string read(const std::wstring& root, const wchar_t* name) {
  char line[256] = "";
  if (FILE* f = _wfopen(file(root, name).c_str(), L"rb")) {
    if (!fgets(line, sizeof line, f)) line[0] = 0;
    fclose(f);
  }
  std::string out = line;
  while (!out.empty() && static_cast<unsigned char>(out.back()) <= ' ') out.pop_back();
  return out;
}
// An empty text takes the file away.
inline bool write(const std::wstring& root, const wchar_t* name, const std::string& text) {
  const std::wstring path = file(root, name);
  if (text.empty()) return DeleteFileW(path.c_str()) || GetLastError() == ERROR_FILE_NOT_FOUND;
  FILE* f = _wfopen(path.c_str(), L"wb");
  if (!f) return false;
  const bool written = fprintf(f, "%s\n", text.c_str()) > 0;
  return !fclose(f) && written;
}

}  // namespace idw::beside_root
