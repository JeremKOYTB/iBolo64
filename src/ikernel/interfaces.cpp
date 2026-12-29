// SPDX-License-Identifier: GPL-3.0-or-later
//
// Numbers and layouts are XNU's (bsd/sys/sockio.h, bsd/net/if.h, route.h, if_mib.h); the answers
// follow iDroid's kernel/bsd_if.cpp (GPL-3.0-or-later).

#include "ikernel/interfaces.h"

#include <cstring>

#include "base/log.h"
#include "ikernel/internet.h"
#include "kernel/device_id.h"
#include "vm/guest_space.h"

namespace idw::ikernel::interfaces {
namespace {

namespace space = guest_space;
namespace net = internet;

constexpr int kEnxio = 6, kEfault = 14, kEaddrnotavail = 49, kEopnotsupp = 102;
constexpr uint8_t kInternet = 2, kLink = 18, kLoopType = 24, kEthernetType = 6;

struct Interface {
  const char* name;
  uint16_t index;
  uint8_t type;
  int32_t flags, mtu;
  uint32_t ip, mask;
  uint8_t hardware_size;
};
constexpr Interface kInterfaces[] = {
    {"lo0", net::kLoopbackIndex, kLoopType, 0x8049, net::kLoopbackMtu, net::kLoopback, 0xFF000000, 0},
    {"en0", net::kEthernetIndex, kEthernetType, 0x8863, net::kEthernetMtu, net::kSelf, net::kMask, 6},
};

template <typename T>
void put(std::vector<uint8_t>& out, size_t at, const T& value) {
  memcpy(&out[at], &value, sizeof value);
}
void put_address(uint8_t* to, uint32_t ip) {
  memcpy(to, net::format(kInternet, {ip, 0}).data(), 16);
}

// The ifreqs of SIOCGIFCONF. Its argument, {size, address}, has no padding.
int list(uint64_t argument) {
  constexpr size_t kEntry = 32;
  uint8_t entries[std::size(kInterfaces) * kEntry] = {};
  uint32_t size;
  uint64_t to;
  for (size_t i = 0; i < std::size(kInterfaces); ++i) {
    memcpy(entries + i * kEntry, kInterfaces[i].name, strlen(kInterfaces[i].name));
    put_address(entries + i * kEntry + 16, kInterfaces[i].ip);
  }
  if (!space::copy_in(&size, argument, sizeof size) || !space::copy_in(&to, argument + 4, sizeof to)) return kEfault;
  size = to ? static_cast<uint32_t>(std::min<size_t>(size / kEntry * kEntry, sizeof entries)) : sizeof entries;
  if (to && size && !space::copy_out(to, entries, size)) return kEfault;
  return space::copy_out(argument, &size, sizeof size) ? 0 : kEfault;
}

// NET_RT_IFLIST and NET_RT_IFLIST2: every interface, followed by its address.
std::vector<uint8_t> interface_list(int family, bool second, int only) {
  constexpr size_t kLinkSize = 24, kAddressSize = 20 + 3 * 16;
  std::vector<uint8_t> out;
  for (const Interface& i : kInterfaces) {
    if (only && only != i.index) continue;
    const size_t base = out.size(), header = second ? 160 : 112, data = base + (second ? 32 : 16), link = base + header;
    out.resize(link + kLinkSize);
    put(out, base, static_cast<uint16_t>(header + kLinkSize));
    out[base + 2] = 5;                      // RTM_VERSION
    out[base + 3] = second ? 0x12 : 0x0E;   // RTM_IFINFO2, RTM_IFINFO
    put(out, base + 4, int32_t{0x10});      // RTA_IFP
    put(out, base + 8, i.flags);
    put(out, base + 12, i.index);
    out[data] = i.type;
    out[data + 3] = i.hardware_size;
    out[data + 4] = i.hardware_size ? 14 : 0;
    put(out, data + 8, i.mtu);
    out[link] = kLinkSize;
    out[link + 1] = kLink;
    put(out, link + 2, i.index);
    out[link + 4] = i.type;
    out[link + 5] = static_cast<uint8_t>(strlen(i.name));
    out[link + 6] = i.hardware_size;
    memcpy(&out[link + 8], i.name, strlen(i.name));
    if (i.hardware_size) memcpy(&out[link + 8 + strlen(i.name)], idroid::device_id::mac_wifi(), i.hardware_size);
    if (family && family != kInternet) continue;
    const size_t at = out.size();
    out.resize(at + kAddressSize);
    put(out, at, static_cast<uint16_t>(kAddressSize));
    out[at + 2] = 5;
    out[at + 3] = 0x0C;                         // RTM_NEWADDR
    put(out, at + 4, int32_t{4 | 0x20 | 0x80});  // the mask, the address, and that for all
    put(out, at + 12, i.index);
    put_address(&out[at + 20], i.mask);
    put_address(&out[at + 36], i.ip);
    put_address(&out[at + 52], i.type == kLoopType ? i.ip : i.ip | ~i.mask);
  }
  return out;
}

// NET_RT_DUMP and its kin: the way out, through the router.
std::vector<uint8_t> routes(int family, int which, int wanted_flags) {
  constexpr size_t kHeader = 92;
  constexpr int32_t kFlags = 1 | 2 | 0x40 | 0x800;  // up, by a gateway, done, static
  constexpr int kByFlags = 2, kByFlagsPrivate = 10, kSecond = 7;
  std::vector<uint8_t> out;
  if (family && family != kInternet) return out;
  if ((which == kByFlags || which == kByFlagsPrivate) && !(kFlags & wanted_flags)) return out;
  out.resize(kHeader + 3 * 16);
  put(out, 0, static_cast<uint16_t>(out.size()));
  out[2] = 5;
  out[3] = which == kSecond ? 0x14 : 4;
  put(out, 4, net::kEthernetIndex);
  put(out, 8, kFlags);
  put(out, 12, int32_t{1 | 2 | 4});  // where to, the gateway, the mask
  if (which == kSecond) put(out, 16, int32_t{1});
  put_address(&out[kHeader], 0);
  put_address(&out[kHeader + 16], net::kRouter);
  put_address(&out[kHeader + 32], 0);
  return out;
}

// struct ifmibdata
void append_counters(const Interface& i, std::vector<uint8_t>* out) {
  constexpr size_t kSize = 180, kData = 52;
  const size_t base = out->size();
  out->resize(base + kSize);
  memcpy(&(*out)[base], i.name, strlen(i.name));
  put(*out, base + 20, i.flags);
  (*out)[base + kData] = i.type;
  (*out)[base + kData + 3] = i.hardware_size;
  (*out)[base + kData + 4] = i.hardware_size ? 14 : 0;
  put(*out, base + kData + 8, i.mtu);
}

}  // namespace

int control(uint32_t request, uint64_t argument) {
  constexpr uint32_t kReturns = 0x40000000;
  if (request == 0xC00C6924) return list(argument);
  char name[17] = {};
  if (!space::copy_in(name, argument, 16)) return kEfault;
  const Interface* i = nullptr;
  for (const Interface& candidate : kInterfaces)
    if (!strcmp(candidate.name, name)) i = &candidate;
  if (!i) return kEnxio;
  const bool lo = i->type == kLoopType;
  const auto answer = [&](const auto& v) { return space::copy_out(argument + 16, &v, sizeof v) ? 0 : kEfault; };
  const auto answer_address = [&](uint32_t ip) {
    uint8_t address[16];
    put_address(address, ip);
    return answer(address);
  };
  switch (request) {
    case 0xC0206911: return answer(static_cast<int16_t>(i->flags));  // SIOCGIFFLAGS
    case 0xC0206921: return answer_address(i->ip);                   // SIOCGIFADDR
    case 0xC0206922: return lo ? answer_address(i->ip) : kEaddrnotavail;
    case 0xC0206923: return lo ? kEaddrnotavail : answer_address(i->ip | ~i->mask);
    case 0xC0206925: return answer_address(i->mask);
    case 0xC0206933: return answer(i->mtu);
    case 0xC0206944: {
      const int32_t sizes[3] = {i->mtu, 68, i->mtu};
      return answer(sizes);
    }
    case 0xC030694C: {  // SIOCGIFINFO_IN6
      const uint32_t neighbours[8] = {static_cast<uint32_t>(i->mtu), static_cast<uint32_t>(i->mtu), 30000, 30000, 1000, 1, 0, 64};
      return answer(neighbours);
    }
    case 0xC020698A: return answer(int32_t{100});  // link quality
    case 0xC020699F: {
      const uint32_t type[3] = {i->type, lo ? 1u : 2u, 0};
      return answer(type);
    }
    case 0xC02069AD: return answer(uint32_t{lo ? 1u : 2u});  // wired
    case 0xC02069D9: return answer(uint64_t{1});
    case 0xC020695B: case 0xC020698E: case 0xC02069A0: case 0xC1206949: return answer(uint32_t{0});
    case 0xC02C6938: case 0xC02C6948: {  // SIOCGIFMEDIA, SIOCGIFXMEDIA: then the room for a list, and the list
      constexpr int32_t kEthernet = 0x20;
      int32_t room;
      uint64_t to;
      if (lo) return kEnxio;
      if (!space::copy_in(&room, argument + 32, sizeof room) || !space::copy_in(&to, argument + 36, sizeof to)) return kEfault;
      if (room > 0 && to && !space::copy_out(to, &kEthernet, sizeof kEthernet)) return kEfault;
      const int32_t media[5] = {kEthernet, 0, 3, kEthernet, 1};  // valid and with a link
      return answer(media);
    }
    default: break;
  }
  // Changes are taken; the interfaces stay as they are.
  if (!(request & kReturns) || request == 0xC0206950 || request == 0xC0206926 || request == 0xC0206928 ||
      request == 0xC080696E || request == 0xC0806982)
    return 0;
  logf("ikernel: missing network interface request %#x", request);
  return kEopnotsupp;
}

bool query(const int* id, uint64_t count, std::vector<uint8_t>* out) {
  constexpr int kRouting = 17, kGeneric = 18, kAll = 3, kSystem = 1, kOne = 2;
  out->clear();
  if (count == 6 && id[1] == kRouting && !id[2]) {
    switch (id[4]) {
      case 3: case 6: *out = interface_list(id[3], id[4] == 6, id[5]); return true;
      case 1: case 2: case 7: case 10: *out = routes(id[3], id[4], id[5]); return true;
      default: return false;
    }
  }
  if (count < 5 || id[1] != kGeneric || id[2]) return false;
  if (count == 5 && id[3] == kSystem && id[4] == 1) {  // the highest index
    out->resize(4);
    put(*out, 0, int32_t{net::kEthernetIndex});
    return true;
  }
  if (count != 6 || id[5] != 1) return false;
  for (const Interface& i : kInterfaces)
    if (id[3] == kAll || (id[3] == kOne && id[4] == i.index)) append_counters(i, out);
  return !out->empty();
}

}  // namespace idw::ikernel::interfaces
