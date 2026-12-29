// SPDX-License-Identifier: GPL-3.0-or-later
//
// Layouts and answers follow iDroid's kernel/codesign_parse.h and codesign.cpp (GPL-3.0-or-later).

#include "ikernel/code_signature.h"

#include <windows.h>
#include <bcrypt.h>

#include <algorithm>
#include <cstring>
#include <map>

#include "base/log.h"
#include "ikernel/path.h"
#include "kernel/macho.h"
#include "vm/guest_space.h"
#include "xnu/codesign_parse.h"
#include "xnu/proc.h"
#include "xnu/trap.h"

namespace idw::ikernel::code_signature {
namespace {

namespace macho = idroid::macho;
namespace proc = idroid::proc;
namespace space = guest_space;
using files::Result;

constexpr int kEnoent = 2, kEsrch = 3, kEio = 5, kEfault = 14, kEinval = 22, kErange = 34;
constexpr uint32_t kMostBytes = 64 << 20;
constexpr uint32_t kSuperBlob = 0xFADE0CC0, kCodeDirectory = 0xFADE0C02, kEntitlements = 0xFADE7171,
                   kEntitlementsDer = 0xFADE7172;

SRWLOCK g_lock = SRWLOCK_INIT;
// A program can be replaced while others run: its file is looked at again after a while.
struct Known {
  std::shared_ptr<const Signature> signature;
  uint64_t written = 0, size = 0, checked = 0;
};
constexpr uint64_t kCheckAfterMs = 1000;
std::map<std::string, Known> g_known;

uint32_t big(const uint8_t* p) { return uint32_t{p[0]} << 24 | uint32_t{p[1]} << 16 | uint32_t{p[2]} << 8 | p[3]; }

class File {
 public:
  explicit File(const std::wstring& path)
      : handle_(CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
                            OPEN_EXISTING, 0, nullptr)) {}
  ~File() {
    if (handle_ != INVALID_HANDLE_VALUE) CloseHandle(handle_);
  }
  File(const File&) = delete;
  std::vector<uint8_t> read(uint64_t offset, uint32_t size) const {
    std::vector<uint8_t> out(size);
    OVERLAPPED at{};
    at.Offset = static_cast<DWORD>(offset);
    at.OffsetHigh = static_cast<DWORD>(offset >> 32);
    DWORD done = 0;
    if (!ReadFile(handle_, out.data(), size, &done, &at) || done != size) out.clear();
    return out;
  }

 private:
  HANDLE handle_;
};

std::string text_at(const std::vector<uint8_t>& blob, uint32_t from, uint32_t end) {
  if (!from || from >= end) return {};
  const char* const s = reinterpret_cast<const char*>(blob.data()) + from;
  return {s, strnlen(s, end - from)};
}

void parse(const std::vector<uint8_t>& blob, Signature* out) {
  const auto size = static_cast<uint32_t>(blob.size());
  const uint32_t count = std::min(big(&blob[8]), (size - 12) / 8);
  for (uint32_t i = 0; i < count; ++i) {
    const uint32_t type = big(&blob[12 + i * 8]), at = big(&blob[16 + i * 8]);
    if (at > size || size - at < 8) continue;
    const uint8_t* const b = &blob[at];
    const uint32_t magic = big(b), length = big(b + 4);
    if (length < 8 || length > size - at) continue;
    const uint32_t end = at + length;
    if (magic == kCodeDirectory && length >= 44) {
      constexpr uint8_t kSha256 = 2;
      constexpr uint32_t kHasTeam = 0x20200;
      if (type == 0) {
        out->identifier = text_at(blob, at + big(b + 20), end);
        if (big(b + 8) >= kHasTeam && length >= 52 && big(b + 48)) out->team = text_at(blob, at + big(b + 48), end);
      }
      if (b[37] == kSha256 && out->hash.empty()) {
        uint8_t digest[32];
        idroid::trap::codesign_parse::sha256(b, length, digest);
        out->hash.assign(digest, digest + 20);
      }
    } else if (magic == kEntitlements) {
      out->entitlements.assign(reinterpret_cast<const char*>(b), length);
    } else if (magic == kEntitlementsDer) {
      out->entitlements_der.assign(b, b + length);
    }
  }
}

std::shared_ptr<const Signature> load(const std::wstring& host) {
  constexpr uint32_t kUniversal = 0xCAFEBABE, kCodeSignature = 0x1D;
  const File file(host);
  auto out = std::make_shared<Signature>();
  std::vector<uint8_t> head = file.read(0, 32);
  if (head.empty()) return nullptr;
  if (big(head.data()) == kUniversal) {
    const uint32_t count = std::min<uint32_t>(big(&head[4]), 16);
    const std::vector<uint8_t> slices = file.read(8, count * 20);
    for (uint32_t i = 0; i < count && !slices.empty(); ++i) {
      const uint8_t* const s = &slices[i * 20];
      if (big(s) != macho::kCpuTypeArm64) continue;
      out->slice = big(s + 8);
      if ((big(s + 4) & 0xFF) == 2) break;  // arm64e
    }
    head = file.read(out->slice, 32);
    if (head.empty()) return nullptr;
  }
  const macho::Header header = macho::parse_header(head.data());
  if (header.magic != macho::kMagic64 || header.sizeofcmds > kMostBytes) return nullptr;
  const std::vector<uint8_t> commands = file.read(out->slice + macho::kHeaderSize, header.sizeofcmds);
  if (commands.empty()) return nullptr;
  uint32_t offset = 0;
  for (uint32_t i = 0; i < header.ncmds; ++i) {
    uint32_t command;
    const uint32_t length = macho::command_at(commands.data(), header.sizeofcmds, offset, &command);
    if (!length) break;
    if (command == kCodeSignature && length >= 16) {
      uint32_t place[2];
      memcpy(place, &commands[offset + 8], sizeof place);
      if (place[1] >= 12 && place[1] <= kMostBytes) {
        std::vector<uint8_t> blob = file.read(out->slice + place[0], place[1]);
        if (!blob.empty() && big(blob.data()) == kSuperBlob) {
          const uint32_t used = big(&blob[4]);
          if (used >= 12 && used <= blob.size()) blob.resize(used);
          parse(blob, out.get());
          out->blob = std::move(blob);
        }
      }
    }
    offset += length;
  }
  return out;
}

// Blobs come with a header of 8 bytes: with too little room only that is given, for its length.
Result give_blob(const void* blob, size_t size, uint64_t to, uint64_t room) {
  uint8_t head[8] = {};
  if (room < sizeof head) return {kErange};
  if (!size) return {space::copy_out(to, head, sizeof head) ? 0 : kEfault};
  if (room >= size) return {space::copy_out(to, blob, size) ? 0 : kEfault};
  const uint32_t length = __builtin_bswap32(static_cast<uint32_t>(size));
  memcpy(head + 4, &length, sizeof length);
  return {space::copy_out(to, head, sizeof head) ? kErange : kEfault};
}
template <typename T>
Result give(const T& value, uint64_t to, uint64_t room) {
  if (room < sizeof value) return {kErange};
  return {space::copy_out(to, &value, sizeof value) ? 0 : kEfault};
}

bool of_the_system(const std::string& path) {
  for (const char* directory : {"/System/", "/usr/", "/bin/", "/sbin/"})
    if (path.starts_with(directory)) return !path.starts_with("/usr/local/");
  return false;
}
bool of_the_platform(const std::string& path, const Signature* signature) {
  if (of_the_system(path) || !signature) return true;
  if (!signature->team.empty()) return false;
  return path.find("/containers/Bundle/Application/") == std::string::npos || signature->identifier.starts_with("com.apple.");
}

}  // namespace

std::shared_ptr<const Signature> of(const std::string& guest_path, int* error) {
  AcquireSRWLockShared(&g_lock);
  const auto found = g_known.find(guest_path);
  Known known = found == g_known.end() ? Known{} : found->second;
  ReleaseSRWLockShared(&g_lock);
  *error = 0;
  const uint64_t now = GetTickCount64();
  if (known.signature && now - known.checked < kCheckAfterMs) return known.signature;
  path::Resolved r;
  if ((*error = path::resolve(guest_path, true, &r))) return nullptr;
  WIN32_FILE_ATTRIBUTE_DATA file{};
  GetFileAttributesExW(r.host.c_str(), GetFileExInfoStandard, &file);
  const uint64_t written = uint64_t{file.ftLastWriteTime.dwHighDateTime} << 32 | file.ftLastWriteTime.dwLowDateTime;
  const uint64_t size = uint64_t{file.nFileSizeHigh} << 32 | file.nFileSizeLow;
  if (!known.signature || known.written != written || known.size != size) known.signature = load(r.host);
  if (!known.signature) {
    *error = kEio;
    return nullptr;
  }
  known.written = written;
  known.size = size;
  known.checked = now;
  AcquireSRWLockExclusive(&g_lock);
  g_known[guest_path] = known;
  ReleaseSRWLockExclusive(&g_lock);
  return known.signature;
}

std::vector<std::string> entitlement(const std::string& guest_path, const std::string& key) {
  int error;
  const auto signature = of(guest_path, &error);
  std::vector<std::string> out;
  if (!signature) return out;
  const std::string& list = signature->entitlements;
  const std::string wanted = "<key>" + key + "</key>";
  size_t at = list.find(wanted);
  if (at == std::string::npos) return out;
  at += wanted.size();
  const auto skip = [&](std::string_view tag) {
    const size_t next = list.find_first_not_of(" \t\r\n", at);
    if (next == std::string::npos || list.compare(next, tag.size(), tag)) return false;
    at = next + tag.size();
    return true;
  };
  if (skip("<false/>")) return out;
  const bool several = skip("<array>");
  while (skip("<string>")) {
    const size_t end = list.find("</string>", at);
    if (end == std::string::npos) break;
    out.push_back(list.substr(at, end - at));
    at = end + 9;
    if (!several) break;
  }
  if (out.empty()) out.emplace_back("true");
  return out;
}

// csops(pid, operation, buffer, size, audit token)
Result call(const uint64_t* a, bool with_token) {
  enum : uint32_t {
    kStatus = 0, kHash = 5, kSlice = 6, kEntitlementsBlob = 7, kBlob = 10, kIdentity = 11, kTeam = 14, kDerBlob = 16,
    kValidationCategory = 17,
  };
  const int32_t pid = static_cast<int32_t>(a[0]) ? static_cast<int32_t>(a[0]) : proc::self_pid();
  const auto operation = static_cast<uint32_t>(a[1]);
  const uint64_t to = a[2], room = a[3];
  if (with_token && a[4]) {
    int32_t token[8];
    if (!space::copy_in(token, a[4], sizeof token)) return {kEfault};
    if (token[5] != pid || token[7] != 1) return {kEsrch};
  }
  const std::string path = proc::path_of_pid(pid);
  if (path.empty()) return {kEsrch};
  int error;
  const auto signature = of(path, &error);
  switch (operation) {
    case kStatus: {
      // valid, hard, kill, restrict, enforcement, library validation, entitlements validated,
      // no untrusted helpers, signed
      constexpr uint32_t kFlags = 0x22007B01, kPlatformBinary = 0x04000000;
      if (!to && !room) return {};
      return give(kFlags | (of_the_platform(path, signature.get()) ? kPlatformBinary : 0), to, room);
    }
    case kValidationCategory: {
      const uint32_t category = of_the_platform(path, signature.get()) ? 1 : 4;  // platform, App Store
      if (!to && !room) return {};
      return give(category, to, room);
    }
    case 1: case 2: case 3: case 8: case 9: case 12: case 13: case 15: return {};  // marks nothing reads
    default: break;
  }
  if (!signature) return {error};
  switch (operation) {
    case kHash: {
      if (room < 20) return {kErange};
      std::vector<uint8_t> hash = signature->hash;
      hash.resize(20);
      return {space::copy_out(to, hash.data(), hash.size()) ? 0 : kEfault};
    }
    case kSlice: return give(signature->slice, to, room);
    case kBlob:
      if (signature->blob.empty()) return {kEnoent};
      return give_blob(signature->blob.data(), signature->blob.size(), to, room);
    case kEntitlementsBlob: return give_blob(signature->entitlements.data(), signature->entitlements.size(), to, room);
    case kDerBlob: return give_blob(signature->entitlements_der.data(), signature->entitlements_der.size(), to, room);
    case kIdentity: case kTeam: {
      const std::string& name = operation == kIdentity ? signature->identifier : signature->team;
      if (name.empty()) return {kEnoent};
      std::vector<uint8_t> blob(8 + name.size() + 1);
      const uint32_t length = __builtin_bswap32(static_cast<uint32_t>(blob.size()));
      memcpy(&blob[4], &length, sizeof length);
      memcpy(&blob[8], name.c_str(), name.size() + 1);
      return give_blob(blob.data(), blob.size(), to, room);
    }
    default:
      logf("ikernel: missing csops operation %u", operation);
      return {kEinval};
  }
}

}  // namespace idw::ikernel::code_signature

namespace idroid::trap {

void codesign_parse::sha256(const uint8_t* data, size_t size, uint8_t out[32]) {
  BCryptHash(BCRYPT_SHA256_ALG_HANDLE, nullptr, 0, const_cast<uint8_t*>(data), static_cast<ULONG>(size), out, 32);
}

bool entitlement(const char* guest_path, const char* key, char* out, size_t size) {
  const std::vector<std::string> values = idw::ikernel::code_signature::entitlement(guest_path, key);
  const std::string value = values.empty() ? "" : values[0];
  if (size) {
    const size_t n = std::min(value.size(), size - 1);
    memcpy(out, value.data(), n);
    out[n] = 0;
  }
  return !values.empty();
}

}  // namespace idroid::trap
