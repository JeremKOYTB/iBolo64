// SPDX-License-Identifier: GPL-3.0-or-later

#include "cli/share.h"

#include <windows.h>
#include <shellapi.h>
#include <winioctl.h>

#include <algorithm>
#include <cstring>
#include <cwchar>
#include <fstream>
#include <iterator>

#include "cli/session.h"
#include "ikernel/path.h"

namespace idw::share {
namespace {

namespace fs = std::filesystem;

constexpr wchar_t kName[] = L"Windows";
constexpr char kGroup[] = "group.com.apple.FileProvider.LocalStorage";

// As ikernel stores what iOS allows in a name and Windows does not (ikernel/path.cpp).
constexpr wchar_t kForbidden[] = L"<>:\"\\|?*";
std::wstring stored_name(std::wstring name) {
  const auto store = [](wchar_t& c) { c = static_cast<wchar_t>(0xF000 + c); };
  for (wchar_t& c : name)
    if (c < 0x20 || wcschr(kForbidden, c)) store(c);
  if (!name.empty() && (name.back() == L'.' || name.back() == L' ')) store(name.back());
  return name;
}
bool is_stored(wchar_t c) { return c > 0xF000 && c < 0xF080; }
std::wstring shown_name(std::wstring name) {
  for (wchar_t& c : name)
    if (is_stored(c)) c = static_cast<wchar_t>(c - 0xF000);
  return name;
}
std::wstring windows_name(std::wstring name) {
  std::replace_if(name.begin(), name.end(), is_stored, L'_');
  return name;
}

bool find_storage(const fs::path& root, fs::path* out) {
  std::error_code error;
  for (const auto& group : fs::directory_iterator(any_length(root / L"private\\var\\mobile\\Containers\\Shared\\AppGroup"), error)) {
    std::ifstream file(group.path() / L".com.apple.mobile_container_manager.metadata.plist", std::ios::binary);
    const std::string metadata{std::istreambuf_iterator<char>(file), {}};
    *out = group.path() / L"File Provider Storage";
    if (metadata.find(kGroup) != std::string::npos && fs::is_directory(*out, error)) return true;
  }
  return false;
}

// A junction needs no rights of an administrator, unlike a symbolic link.
bool make_junction(const fs::path& at, const fs::path& to) {
  std::wstring target = to.wstring();
  if (!target.compare(0, 4, L"\\\\?\\")) target.erase(0, 4);
  const std::wstring native = L"\\??\\" + target;
  struct Header {
    DWORD tag;
    WORD size, reserved, name_at, name_size, shown_at, shown_size;
  } h{};
  const size_t names = (native.size() + 1 + target.size() + 1) * sizeof(wchar_t);
  std::vector<char> data(sizeof h + names);
  if (data.size() > MAXIMUM_REPARSE_DATA_BUFFER_SIZE) return false;
  h.tag = IO_REPARSE_TAG_MOUNT_POINT;
  h.size = static_cast<WORD>(8 + names);
  h.name_size = static_cast<WORD>(native.size() * sizeof(wchar_t));
  h.shown_at = static_cast<WORD>(h.name_size + sizeof(wchar_t));
  h.shown_size = static_cast<WORD>(target.size() * sizeof(wchar_t));
  memcpy(data.data(), &h, sizeof h);
  memcpy(data.data() + sizeof h, native.c_str(), h.name_size);
  memcpy(data.data() + sizeof h + h.shown_at, target.c_str(), h.shown_size);
  if (!CreateDirectoryW(at.c_str(), nullptr)) return false;
  const HANDLE directory = CreateFileW(at.c_str(), GENERIC_WRITE, 0, nullptr, OPEN_EXISTING,
                                       FILE_FLAG_OPEN_REPARSE_POINT | FILE_FLAG_BACKUP_SEMANTICS, nullptr);
  DWORD done;
  const bool made = directory != INVALID_HANDLE_VALUE && DeviceIoControl(directory, FSCTL_SET_REPARSE_POINT, data.data(),
                                                                         static_cast<DWORD>(data.size()), nullptr, 0, &done, nullptr);
  if (directory != INVALID_HANDLE_VALUE) CloseHandle(directory);
  if (!made) RemoveDirectoryW(at.c_str());
  return made;
}

// Links stay behind: those of Windows lead out of the folder, those of iOS mean nothing here.
bool is_link(const fs::path& p) {
  WIN32_FIND_DATAW found;
  const HANDLE search = FindFirstFileW(p.c_str(), &found);
  if (search == INVALID_HANDLE_VALUE) return false;
  FindClose(search);
  const DWORD a = found.dwFileAttributes;
  // Files of a cloud have other tags.
  if (a & FILE_ATTRIBUTE_REPARSE_POINT) return found.dwReserved0 == IO_REPARSE_TAG_SYMLINK || found.dwReserved0 == IO_REPARSE_TAG_MOUNT_POINT;
  if (!(a & FILE_ATTRIBUTE_SYSTEM) || (a & FILE_ATTRIBUTE_DIRECTORY)) return false;
  constexpr auto& kMark = ikernel::path::kLinkMark;
  char start[sizeof kMark - 1]{};
  std::ifstream(p, std::ios::binary).read(start, sizeof start);
  return !memcmp(start, kMark, sizeof start);
}
bool copy(const fs::path& from, const fs::path& to, std::wstring (*name)(std::wstring), std::error_code* error) {
  if (is_link(from)) return true;
  if (!fs::is_directory(from, *error)) return !*error && fs::copy_file(from, to, *error);
  if (!fs::create_directory(to, *error)) return false;
  for (const auto& entry : fs::directory_iterator(from, *error))
    if (!copy(entry.path(), to / name(entry.path().filename().wstring()), name, error)) return false;
  return !*error;
}
// Under another name until it is complete: nobody finds half a file.
bool bring(const fs::path& from, const fs::path& to, std::wstring (*name)(std::wstring), std::wstring* wrong) {
  std::error_code error, ignored;
  if (GetFileAttributesW(to.c_str()) != INVALID_FILE_ATTRIBUTES) {
    *wrong = shown_name(to.filename().wstring()) + L": is there already";
    return false;
  }
  if (is_link(from)) {
    *wrong = from.filename().wstring() + L": is a link";
    return false;
  }
  const fs::path part = to.parent_path() / (L".ibolo64-" + std::to_wstring(GetCurrentProcessId()) + L".part");
  if (copy(from, part, name, &error)) fs::rename(part, to, error);
  if (!error) return true;
  fs::remove_all(part, ignored);
  *wrong = shown_name(from.filename().wstring()) + L": cannot be copied (error " + std::to_wstring(error.value()) + L")";
  return false;
}

class Folder {
 public:
  bool open(const fs::path& root, std::wstring* wrong) {
    fs::path storage;
    std::error_code error;
    if (!find_storage(root, &storage)) {
      *wrong = L"iOS has no place for files yet: open the app Files in it once";
      return false;
    }
    place_ = storage / kName;
    fs::create_directory(place_, error);
    if (!fs::is_directory(place_, error)) {
      *wrong = L"the folder cannot be made (error " + std::to_wstring(error.value()) + L")";
      return false;
    }
    link_ = fs::absolute(root, error).parent_path() / L"shared";
    if (!fs::equivalent(link_, place_, error)) {
      // One that leads to where the folder was before; anything else at that place stays.
      if (GetFileAttributesW(link_.c_str()) != INVALID_FILE_ATTRIBUTES && is_link(link_)) RemoveDirectoryW(link_.c_str());
      if (!make_junction(link_, place_)) link_ = place_;
    }
    return true;
  }
  const fs::path& place() const { return place_; }
  const fs::path& link() const { return link_; }

  // Of something in the folder, never of the folder itself or what is outside of it.
  bool find(const std::wstring& name, fs::path* out, std::wstring* wrong) const {
    *out = place_;
    size_t parts = 0;
    for (size_t at = 0; at <= name.size();) {
      const size_t end = std::min(name.find_first_of(L"/\\", at), name.size());
      const std::wstring part = name.substr(at, end - at);
      at = end + 1;
      if (part.empty() && at > name.size() && parts) break;
      if (part.empty() || part == L"." || part == L".." || is_link(*out)) {
        *wrong = name + L": is not in the shared folder";
        return false;
      }
      *out /= stored_name(part);
      ++parts;
    }
    if (GetFileAttributesW(out->c_str()) != INVALID_FILE_ATTRIBUTES) return true;
    *wrong = name + L": no such file in the shared folder";
    return false;
  }

 private:
  fs::path place_, link_;
};

bool list(const fs::path& directory, std::wstring* out) {
  struct Line {
    std::wstring name;
    bool directory;
    uintmax_t size;
  };
  std::vector<Line> lines;
  std::error_code error, unknown;
  for (const auto& e : fs::directory_iterator(directory, error)) {
    const bool folder = e.is_directory(unknown);
    const uintmax_t size = folder ? 0 : e.file_size(unknown);
    lines.push_back({shown_name(e.path().filename().wstring()), folder, unknown ? 0 : size});
  }
  std::sort(lines.begin(), lines.end(), [](const Line& a, const Line& b) { return a.name < b.name; });
  for (const Line& l : lines) *out += (l.directory ? L"-" : std::to_wstring(l.size)) + L"\t" + l.name + (l.directory ? L"/\n" : L"\n");
  return !error;
}

}  // namespace

bool command(const fs::path& root, const std::vector<std::wstring>& words, std::wstring* out, std::wstring* wrong) {
  const std::wstring what = words.empty() ? L"" : words[0];
  const size_t count = words.empty() ? 0 : words.size() - 1;
  struct Form {
    const wchar_t* name;
    size_t least, most;
  };
  constexpr Form kForms[] = {{L"", 0, 0},     {L"ls", 0, 1}, {L"put", 1, SIZE_MAX}, {L"get", 1, 2},
                             {L"open", 0, 0}, {L"link", 1, 1}};
  const auto form = std::find_if(std::begin(kForms), std::end(kForms), [&](const Form& f) { return what == f.name; });
  if (form == std::end(kForms) || count < form->least || count > form->most) {
    *wrong = L"share: ls [FOLDER], put FILE..., get NAME [TO], open or link PLACE";
    return false;
  }
  Folder folder;
  if (!folder.open(root, wrong)) return false;
  std::error_code error;
  fs::path place;
  if (what.empty()) {
    *out = L"Windows: " + folder.link().wstring() + L"\niOS:     Files > On My iPhone > " + kName + L"\n";
  } else if (what == L"ls") {
    place = folder.place();
    if (count && !folder.find(words[1], &place, wrong)) return false;
    if (!fs::is_directory(place, error) || is_link(place) || !list(place, out)) {
      *wrong = (count ? words[1] : what) + L": is not a folder";
      return false;
    }
  } else if (what == L"put") {
    for (size_t i = 1; i <= count; ++i) {
      fs::path from = any_length(words[i]);
      if (!from.has_filename()) from = from.parent_path();
      if (!fs::exists(from, error)) {
        *wrong = words[i] + L": no such file";
        return false;
      }
      if (!bring(from, folder.place() / from.filename(), stored_name, wrong)) return false;
      *out += from.filename().wstring() + L"\n";
    }
  } else if (what == L"get") {
    if (!folder.find(words[1], &place, wrong)) return false;
    fs::path to = any_length(count == 2 ? fs::path(words[2]) : fs::current_path(error));
    if (fs::is_directory(to, error)) to /= windows_name(place.filename().wstring());
    if (!bring(place, to, windows_name, wrong)) return false;
    *out = to.wstring().substr(4) + L"\n";
  } else if (what == L"open") {
    if (reinterpret_cast<INT_PTR>(ShellExecuteW(nullptr, L"open", folder.link().c_str(), nullptr, nullptr, SW_SHOWNORMAL)) <= 32) {
      *wrong = L"Windows cannot open " + folder.link().wstring();
      return false;
    }
  } else {
    if (!make_junction(fs::absolute(words[1], error), folder.place())) {
      *wrong = words[1] + L": cannot be made, or is there already";
      return false;
    }
    *out = words[1] + L"\n";
  }
  return true;
}

}  // namespace idw::share
