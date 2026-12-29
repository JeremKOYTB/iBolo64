// SPDX-License-Identifier: GPL-3.0-or-later

// The network as the guest sees it: an Ethernet, en0, with one address of its own, behind which
// the session's host makes the real connections (wrappers/network_host.h). The numbers are always
// the same, whatever network the PC is in.
#pragma once
#include <cstdint>
#include <cstring>
#include <string>

namespace idw::ikernel::internet {

// IPv4 addresses are numbers in the host's order here.
constexpr uint32_t address(uint32_t a, uint32_t b, uint32_t c, uint32_t d) { return a << 24 | b << 16 | c << 8 | d; }
inline constexpr uint32_t kLoopback = address(127, 0, 0, 1), kSelf = address(10, 0, 2, 15), kMask = 0xFFFFFF00,
                          kRouter = address(10, 0, 2, 2), kResolver = address(10, 0, 2, 3);
inline constexpr uint16_t kLoopbackIndex = 1, kEthernetIndex = 4;
inline constexpr int32_t kLoopbackMtu = 16384, kEthernetMtu = 1500;
inline constexpr uint16_t kResolverPort = 53;

struct Endpoint {
  uint32_t ip = 0;
  uint16_t port = 0;
};

inline bool is_local(uint32_t ip) { return ip >> 24 == 127 || ip == kSelf || !ip; }
inline bool is_group(uint32_t ip) { return ip >> 28 == 14 || ip == 0xFFFFFFFF || ip == (kSelf | ~kMask); }

// From a Darwin sockaddr_in or sockaddr_in6. Of IPv6 there are only the loopback, the address
// for any, and IPv4 in it: false for the others.
inline bool parse(const std::string& s, Endpoint* out) {
  constexpr char kV4 = 2, kV6 = 30;
  const auto* b = reinterpret_cast<const uint8_t*>(s.data());
  if (s.size() >= 8 && s[1] == kV4) {
    *out = {address(b[4], b[5], b[6], b[7]), static_cast<uint16_t>(b[2] << 8 | b[3])};
    return true;
  }
  if (s.size() < 24 || s[1] != kV6) return false;
  static constexpr uint8_t kZeros[10] = {};
  const uint8_t* const a = b + 8;
  if (memcmp(a, kZeros, sizeof kZeros)) return false;
  const uint32_t last = address(a[12], a[13], a[14], a[15]);
  const bool mapped = a[10] == 0xFF && a[11] == 0xFF;
  if (!mapped && (a[10] || a[11] || last > 1)) return false;
  *out = {mapped ? last : last ? kLoopback : 0, static_cast<uint16_t>(b[2] << 8 | b[3])};
  return true;
}

inline std::string format(int domain, const Endpoint& e) {
  constexpr int kV6 = 30;
  std::string s(domain == kV6 ? 28 : 16, '\0');
  const auto byte = [](uint32_t v) { return static_cast<char>(v & 0xFF); };
  s[0] = static_cast<char>(s.size());
  s[1] = static_cast<char>(domain);
  s[2] = byte(e.port >> 8);
  s[3] = byte(e.port);
  if (domain != kV6) {
    for (int i = 0; i < 4; ++i) s[4 + i] = byte(e.ip >> (24 - 8 * i));
  } else if (e.ip == kLoopback) {
    s[23] = 1;
  } else if (e.ip) {
    s[18] = s[19] = byte(0xFF);
    for (int i = 0; i < 4; ++i) s[20 + i] = byte(e.ip >> (24 - 8 * i));
  }
  return s;
}

}  // namespace idw::ikernel::internet
