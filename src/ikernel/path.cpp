// SPDX-License-Identifier: GPL-3.0-or-later

#include "ikernel/path.h"

#include <windows.h>

#include <cstdlib>
#include <cstring>
#include <vector>

namespace idw::ikernel::path {
namespace {

constexpr int kEnoent = 2, kEio = 5, kEacces = 13, kEbusy = 16, kEexist = 17, kEnotdir = 20, kEinval = 22,
              kEnospc = 28, kEpipe = 32, kEloop = 62, kEnametoolong = 63, kEnotempty = 66, kEilseq = 92;
constexpr size_t kPathMax = 1024, kNameMax = 255;
constexpr int kMaxLinks = 32;

std::wstring g_root;  // \\?\ form, without a trailing separator; empty: no files
SRWLOCK g_cwd_lock = SRWLOCK_INIT;
std::string g_cwd = "/";
thread_local std::string t_cwd;  // of this thread alone; empty: it uses the process's
bool g_sealed;
HANDLE g_root_handle = INVALID_HANDLE_VALUE;
std::wstring g_final_root;  // as the host names open files in it
// The links in the root directory of a system volume, which stay as they are. Every other path starts
// with one of them: known, it takes one look at the disk instead of one for each part.
struct RootLink {
  const char* name;
  std::string target;
} g_root_links[] = {{"var", {}}, {"tmp", {}}, {"etc", {}}};

bool final_path(HANDLE handle, std::wstring* out) {
  out->resize(1024);
  DWORD n = GetFinalPathNameByHandleW(handle, out->data(), static_cast<DWORD>(out->size()), 0);
  if (n >= out->size()) {
    out->resize(n + 1);
    n = GetFinalPathNameByHandleW(handle, out->data(), static_cast<DWORD>(out->size()), 0);
  }
  if (!n || n >= out->size()) return false;
  out->resize(n);
  return true;
}

void push_components(const std::string& path, std::vector<std::string>* pending) {
  // In reverse, so that the next one is at the back.
  size_t end = path.size();
  while (end > 0) {
    const size_t slash = path.rfind('/', end - 1);
    const size_t start = slash == std::string::npos ? 0 : slash + 1;
    if (end > start) pending->push_back(path.substr(start, end - start));
    if (slash == std::string::npos) break;
    end = slash;
  }
}

// Most paths have no link in them. A link is a file for the host, so that nothing can be found
// behind one: when the host finds the whole path, or everything but its end, no part is a link.
bool resolve_at_once(const std::vector<std::string>& reversed, bool follow, bool want_directory, Resolved* out) {
  std::wstring host = g_root, wide;
  std::string guest;
  for (auto name = reversed.rbegin(); name != reversed.rend(); ++name) {
    if (*name == ".") continue;
    if (*name == ".." || name->size() > kNameMax || !host_name(*name, &wide)) return false;
    host += L'\\';
    host += wide;
    guest += '/';
    guest += *name;
  }
  if (guest.empty()) return false;
  const DWORD attributes = GetFileAttributesW(host.c_str());
  if (attributes == INVALID_FILE_ATTRIBUTES) {
    if (GetLastError() != ERROR_FILE_NOT_FOUND) return false;
  } else if (((attributes & FILE_ATTRIBUTE_SYSTEM) && (follow || want_directory)) ||
             (want_directory && !(attributes & FILE_ATTRIBUTE_DIRECTORY))) {
    return false;
  }
  out->host = std::move(host);
  out->guest = std::move(guest);
  return true;
}

}  // namespace

std::string current_directory() {
  if (!t_cwd.empty()) return t_cwd;
  AcquireSRWLockShared(&g_cwd_lock);
  std::string cwd = g_cwd;
  ReleaseSRWLockShared(&g_cwd_lock);
  return cwd;
}

bool host_name(const std::string& name, std::wstring* out) {
  const int n = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, name.data(), static_cast<int>(name.size()),
                                    nullptr, 0);
  if (n <= 0) return false;
  out->resize(n);
  MultiByteToWideChar(CP_UTF8, 0, name.data(), static_cast<int>(name.size()), out->data(), n);
  for (wchar_t& c : *out)
    if (c < 0x20 || wcschr(L"<>:\"\\|?*", c)) c = static_cast<wchar_t>(0xF000 + c);
  wchar_t& last = out->back();
  if (last == L'.' || last == L' ') last = static_cast<wchar_t>(0xF000 + last);
  return true;
}

std::string guest_name(const wchar_t* name, size_t length) {
  std::wstring wide(name, length);
  for (wchar_t& c : wide)
    if (c > 0xF000 && c < 0xF080) c = static_cast<wchar_t>(c - 0xF000);
  const int n = WideCharToMultiByte(CP_UTF8, 0, wide.data(), static_cast<int>(length), nullptr, 0, nullptr, nullptr);
  std::string out(n, 0);
  WideCharToMultiByte(CP_UTF8, 0, wide.data(), static_cast<int>(length), out.data(), n, nullptr, nullptr);
  return out;
}

bool sealed() { return g_sealed; }

int path_of_handle(void* handle, std::string* guest) {
  std::wstring host;
  if (!final_path(handle, &host)) return error_from_host(GetLastError());
  const size_t root = g_final_root.size();
  if (!root || host.compare(0, root, g_final_root) || (host.size() > root && host[root] != L'\\')) return kEnoent;
  guest->clear();
  for (size_t at = root; at < host.size();) {
    size_t end = host.find(L'\\', at + 1);
    if (end == std::wstring::npos) end = host.size();
    *guest += '/' + guest_name(host.data() + at + 1, end - at - 1);
    at = end;
  }
  if (guest->empty()) *guest = "/";
  return 0;
}

int path_of_inode(uint64_t inode, std::string* guest) {
  FILE_ID_DESCRIPTOR id{};
  id.dwSize = sizeof id;
  id.Type = FileIdType;
  id.FileId.QuadPart = static_cast<int64_t>(inode);
  const HANDLE file = OpenFileById(g_root_handle, &id, FILE_READ_ATTRIBUTES,
                                   FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
                                   FILE_FLAG_BACKUP_SEMANTICS);
  if (file == INVALID_HANDLE_VALUE) return kEnoent;
  const int error = path_of_handle(file, guest);
  CloseHandle(file);
  return error;
}

std::wstring beside_root(const std::wstring& name) {
  return g_root.substr(0, g_root.find_last_of(L'\\') + 1) + name;
}

bool set_root(const wchar_t* directory) {
  const DWORD size = GetFullPathNameW(directory, 0, nullptr, nullptr);
  if (!size) return false;
  std::wstring full(size, L'\0');
  full.resize(GetFullPathNameW(directory, size, full.data(), nullptr));
  while (!full.empty() && full.back() == L'\\') full.pop_back();
  if (full.rfind(L"\\\\", 0) != 0) full = L"\\\\?\\" + full;
  const DWORD attributes = GetFileAttributesW(full.c_str());
  if (attributes == INVALID_FILE_ATTRIBUTES || !(attributes & FILE_ATTRIBUTE_DIRECTORY)) return false;
  g_root = full;
  SECURITY_ATTRIBUTES inherit{sizeof inherit, nullptr, TRUE};
  g_root_handle = CreateFileW(full.c_str(), FILE_READ_ATTRIBUTES, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                              &inherit, OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS, nullptr);
  if (g_root_handle == INVALID_HANDLE_VALUE || !final_path(g_root_handle, &g_final_root)) return false;
  g_sealed = GetFileAttributesW((full + L"\\.system-volume").c_str()) != INVALID_FILE_ATTRIBUTES;
  if (g_sealed)
    for (RootLink& link : g_root_links)
      if (!read_link(full + L'\\' + std::wstring(link.name, link.name + strlen(link.name)), &link.target)) link.target.clear();
  return true;
}

int resolve(const std::string& path, bool follow, Resolved* out, const std::string* base, bool no_links) {
  if (path.empty() || g_root.empty()) return kEnoent;
  if (path.size() >= kPathMax) return kEnametoolong;
  // "/.nofollow/PATH" and "/.resolve/FLAGS/PATH" ask for a path without links.
  std::string guest = path;
  if (!guest.compare(0, 11, "/.nofollow/")) {
    guest.erase(0, 10);
    no_links = true;
  } else if (!guest.compare(0, 10, "/.resolve/")) {
    const size_t slash = guest.find('/', 10);
    if (slash == std::string::npos) return kEnoent;
    no_links |= strtoul(guest.c_str() + 10, nullptr, 0) & 1;
    guest.erase(0, slash);
  }
  std::vector<std::string> pending, names;
  std::vector<size_t> host_ends;
  std::wstring host = g_root;
  bool want_directory = guest.back() == '/';
  push_components(guest, &pending);
  if (guest[0] != '/') push_components(base ? *base : current_directory(), &pending);
  if (!no_links && (pending.size() > 1 || follow))
    for (const RootLink& link : g_root_links)
      if (!link.target.empty() && !pending.empty() && pending.back() == link.name) {
        pending.pop_back();
        push_components(link.target, &pending);
        break;
      }
  if (resolve_at_once(pending, follow, want_directory, out)) return 0;

  for (int links = 0; !pending.empty();) {
    const std::string name = std::move(pending.back());
    pending.pop_back();
    if (name == ".") continue;
    if (name == "..") {
      if (names.empty()) continue;
      names.pop_back();
      host.resize(host_ends.back());
      host_ends.pop_back();
      continue;
    }
    if (name.size() > kNameMax) return kEnametoolong;
    std::wstring wide;
    if (!host_name(name, &wide)) return kEilseq;
    const size_t before = host.size();
    host += L'\\';
    host += wide;
    const bool last = pending.empty();
    const DWORD attributes = GetFileAttributesW(host.c_str());
    if (attributes == INVALID_FILE_ATTRIBUTES) {
      if (!last) return error_from_host(GetLastError());
    } else if ((attributes & FILE_ATTRIBUTE_SYSTEM) && (!last || follow || want_directory)) {
      std::string target;
      if (read_link(host, &target)) {
        if (no_links || ++links > kMaxLinks) return kEloop;
        if (target.empty()) return kEnoent;
        if (last && target.back() == '/') want_directory = true;
        push_components(target, &pending);
        host.resize(before);
        if (target[0] == '/') {
          host = g_root;
          names.clear();
          host_ends.clear();
        }
        continue;
      }
    }
    if (attributes != INVALID_FILE_ATTRIBUTES && !(attributes & FILE_ATTRIBUTE_DIRECTORY) && (!last || want_directory))
      return kEnotdir;
    names.push_back(name);
    host_ends.push_back(before);
  }
  // "\\?\C:" names the volume, not its root directory.
  out->host = names.empty() ? host + L'\\' : host;
  out->guest.clear();
  for (const std::string& name : names) out->guest += '/' + name;
  if (names.empty()) out->guest = "/";
  return 0;
}

bool read_link(const std::wstring& host, std::string* target) {
  constexpr size_t kMark = sizeof kLinkMark - 1;
  const HANDLE file = CreateFileW(host.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                                  nullptr, OPEN_EXISTING, 0, nullptr);
  if (file == INVALID_HANDLE_VALUE) return false;
  char text[kMark + kPathMax];
  DWORD size = 0;
  const bool ok = ReadFile(file, text, sizeof text, &size, nullptr);
  CloseHandle(file);
  if (!ok || size < kMark || memcmp(text, kLinkMark, kMark)) return false;
  target->assign(text + kMark, size - kMark);
  return true;
}

int make_link(const std::wstring& host, const std::string& target) {
  if (target.size() >= kPathMax) return kEnametoolong;
  const HANDLE file = CreateFileW(host.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW, FILE_ATTRIBUTE_SYSTEM, nullptr);
  if (file == INVALID_HANDLE_VALUE) return error_from_host(GetLastError());
  const std::string text = kLinkMark + target;
  DWORD written;
  const bool ok = WriteFile(file, text.data(), static_cast<DWORD>(text.size()), &written, nullptr);
  const DWORD error = GetLastError();
  CloseHandle(file);
  if (ok) return 0;
  DeleteFileW(host.c_str());
  return error_from_host(error);
}

int change_directory(const std::string& guest, bool of_thread) {
  Resolved r;
  if (int error = resolve(guest, true, &r)) return error;
  const DWORD attributes = GetFileAttributesW(r.host.c_str());
  if (attributes == INVALID_FILE_ATTRIBUTES) return error_from_host(GetLastError());
  if (!(attributes & FILE_ATTRIBUTE_DIRECTORY)) return kEnotdir;
  if (of_thread) {
    t_cwd = r.guest;
    return 0;
  }
  AcquireSRWLockExclusive(&g_cwd_lock);
  g_cwd = r.guest;
  ReleaseSRWLockExclusive(&g_cwd_lock);
  return 0;
}

void forget_thread_directory() { t_cwd.clear(); }

int error_from_host(unsigned long error) {
  switch (error) {
    case ERROR_FILE_NOT_FOUND:
    case ERROR_PATH_NOT_FOUND:
    case ERROR_INVALID_NAME: return kEnoent;
    case ERROR_ACCESS_DENIED: return kEacces;
    case ERROR_FILE_EXISTS:
    case ERROR_ALREADY_EXISTS: return kEexist;
    case ERROR_DIR_NOT_EMPTY: return kEnotempty;
    case ERROR_DIRECTORY: return kEnotdir;
    case ERROR_USER_MAPPED_FILE:
    case ERROR_SHARING_VIOLATION:
    case ERROR_LOCK_VIOLATION: return kEbusy;
    case ERROR_DISK_FULL:
    case ERROR_HANDLE_DISK_FULL: return kEnospc;
    case ERROR_BROKEN_PIPE:
    case ERROR_NO_DATA: return kEpipe;
    case ERROR_NEGATIVE_SEEK:
    case ERROR_INVALID_PARAMETER: return kEinval;
    case ERROR_FILENAME_EXCED_RANGE: return kEnametoolong;
    default: return kEio;
  }
}

}  // namespace idw::ikernel::path
