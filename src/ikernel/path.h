// SPDX-License-Identifier: GPL-3.0-or-later

// Guest paths. The guest's "/" is a host directory, and no guest path leads out of it.
//
// Windows needs a privilege to make symbolic links and forbids some characters in names:
// a guest link is a small file with the system attribute whose text is kLinkMark and the
// target, and a forbidden character c is stored as U+F000 + c.
#pragma once
#include <cstdint>
#include <string>

namespace idw::ikernel::path {

inline constexpr char kLinkMark[] = "!idw-link\n";

bool set_root(const wchar_t* directory);

// The host path of `name` in the directory that holds the root.
std::wstring beside_root(const std::wstring& name);

struct Resolved {
  std::wstring host;  // usable with the W functions at any length
  std::string guest;  // absolute, without links, "." and ".."
};

// Returns 0 or a Darwin errno. The last component need not exist. It is followed when it
// is a link and `follow` is set. A relative path starts at `base`, by default the current
// directory. With `no_links` a link anywhere in the path is an error.
int resolve(const std::string& path, bool follow, Resolved* out, const std::string* base = nullptr,
            bool no_links = false);

// Guest paths of an open host file, wherever it has been moved, and of the file with an inode number.
int path_of_handle(void* handle, std::string* guest);
int path_of_inode(uint64_t inode, std::string* guest);
// A name in a host directory as the guest knows it, and the other way round.
std::string guest_name(const wchar_t* name, size_t length);
bool host_name(const std::string& name, std::wstring* out);

// Whether the root is an unpacked system, whose system volume must not be written to.
bool sealed();

// The target when `host` is a guest link.
bool read_link(const std::wstring& host, std::string* target);
int make_link(const std::wstring& host, const std::string& target);

int change_directory(const std::string& guest, bool of_thread = false);
void forget_thread_directory();
std::string current_directory();

// Darwin errno for a Windows error.
int error_from_host(unsigned long error);

}  // namespace idw::ikernel::path
