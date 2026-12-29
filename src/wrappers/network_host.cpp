// SPDX-License-Identifier: GPL-3.0-or-later

#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#include <iphlpapi.h>

#include "wrappers/network_host.h"

#include <map>
#include <vector>

#include "base/log.h"
#include "ikernel/channels.h"
#include "ikernel/internet.h"
#include "xnu/signals.h"

namespace idw::network_host {
namespace {

namespace channels = ikernel::channels;
namespace net = ikernel::internet;

constexpr size_t kPiece = 64 * 1024;

struct Line {
  SOCKET socket = INVALID_SOCKET;
  bool stream = false, connecting = false;
  bool said_end = false;    // the guest's end of the stream has been passed on
  bool heard_end = false;   // and the other side's
  uint32_t room = 0;        // for data to the guest
  std::vector<uint8_t> out;  // taken from the guest, not sent yet
  size_t sent = 0;
};

std::map<uint32_t, Line> g_lines;
SOCKET g_bell = INVALID_SOCKET;  // a UDP socket connected to itself: something to wake WSAPoll() with
net::Endpoint g_resolver;
ULONGLONG g_resolver_time;

int darwin_error(int error) {
  switch (error) {
    case WSAECONNREFUSED: return 61;
    case WSAETIMEDOUT: return 60;
    case WSAENETUNREACH: case WSAEACCES: return 51;
    case WSAEHOSTUNREACH: return 65;
    case WSAECONNABORTED: return 53;
    case WSAEADDRNOTAVAIL: return 49;
    default: return 54;  // ECONNRESET
  }
}

// The DNS server of the PC's best connection. It is looked up again now and then.
net::Endpoint resolver() {
  constexpr ULONGLONG kKeep = 10000;
  if (g_resolver.ip && GetTickCount64() - g_resolver_time < kKeep) return g_resolver;
  g_resolver_time = GetTickCount64();
  ULONG size = 32 * 1024;
  std::vector<uint8_t> memory;
  ULONG error;
  do {
    memory.resize(size);
    error = GetAdaptersAddresses(AF_INET, GAA_FLAG_INCLUDE_GATEWAYS | GAA_FLAG_SKIP_ANYCAST | GAA_FLAG_SKIP_MULTICAST, nullptr,
                                 reinterpret_cast<IP_ADAPTER_ADDRESSES*>(memory.data()), &size);
  } while (error == ERROR_BUFFER_OVERFLOW);
  if (error) return g_resolver;
  ULONG best = ~0ul;
  for (const auto* a = reinterpret_cast<const IP_ADAPTER_ADDRESSES*>(memory.data()); a; a = a->Next) {
    if (a->OperStatus != IfOperStatusUp || !a->FirstGatewayAddress || a->Ipv4Metric >= best) continue;
    for (const auto* d = a->FirstDnsServerAddress; d; d = d->Next) {
      if (d->Address.lpSockaddr->sa_family != AF_INET) continue;
      best = a->Ipv4Metric;
      g_resolver = {ntohl(reinterpret_cast<const sockaddr_in*>(d->Address.lpSockaddr)->sin_addr.s_addr), net::kResolverPort};
      break;
    }
  }
  return g_resolver;
}

bool is_resolver(const net::Endpoint& e) { return e.ip == net::kResolver && e.port == net::kResolverPort; }
sockaddr_in host_address(net::Endpoint to) {
  if (is_resolver(to)) to = resolver();
  sockaddr_in out{};
  out.sin_family = AF_INET;
  out.sin_port = htons(to.port);
  out.sin_addr.s_addr = htonl(to.ip);
  return out;
}

void close(uint32_t id) {
  const auto it = g_lines.find(id);
  if (it->second.socket != INVALID_SOCKET) closesocket(it->second.socket);
  g_lines.erase(it);
  channels::line_close(id);
}
void fail(uint32_t id, int error) {
  channels::line_failed(id, error);
  close(id);
}

// False: the line is over.
bool open(uint32_t id, Line& line, const channels::LineInfo& info) {
  line.stream = info.stream;
  line.socket = WSASocketW(AF_INET, info.stream ? SOCK_STREAM : SOCK_DGRAM, 0, nullptr, 0,
                           WSA_FLAG_OVERLAPPED | WSA_FLAG_NO_HANDLE_INHERIT);
  u_long on = 1;
  if (line.socket == INVALID_SOCKET || ioctlsocket(line.socket, FIONBIO, &on)) {
    fail(id, darwin_error(WSAGetLastError()));
    return false;
  }
  if (!info.stream) {
    // An answer that nobody is there must not end the socket's receiving.
    constexpr DWORD kReportResets = 0x9800000C;  // SIO_UDP_CONNRESET
    BOOL report = FALSE;
    DWORD done;
    WSAIoctl(line.socket, kReportResets, &report, sizeof report, nullptr, 0, &done, nullptr, nullptr);
    return true;
  }
  const BOOL yes = TRUE;
  setsockopt(line.socket, IPPROTO_TCP, TCP_NODELAY, reinterpret_cast<const char*>(&yes), sizeof yes);
  const sockaddr_in to = host_address(info.to);
  if (!::connect(line.socket, reinterpret_cast<const sockaddr*>(&to), sizeof to)) {
    channels::line_connected(id);
  } else if (WSAGetLastError() == WSAEWOULDBLOCK) {
    line.connecting = true;
  } else {
    fail(id, darwin_error(WSAGetLastError()));
    return false;
  }
  return true;
}

// Passes on what the guest has written, as far as it goes. False: the line is over.
bool push(uint32_t id, Line& line) {
  if (line.connecting) return true;
  for (;;) {
    if (line.sent == line.out.size()) {
      line.out.clear();
      line.sent = 0;
      net::Endpoint to;
      const bool any = channels::line_take(id, kPiece, &line.out, &to);
      if (!any) break;
      if (!line.stream) {
        // A datagram goes or is lost.
        const sockaddr_in address = host_address(to);
        sendto(line.socket, reinterpret_cast<const char*>(line.out.data()), static_cast<int>(line.out.size()), 0,
               reinterpret_cast<const sockaddr*>(&address), sizeof address);
        line.out.clear();
        continue;
      }
    }
    const int n = ::send(line.socket, reinterpret_cast<const char*>(line.out.data() + line.sent),
                         static_cast<int>(line.out.size() - line.sent), 0);
    if (n < 0) {
      if (WSAGetLastError() == WSAEWOULDBLOCK) return true;
      fail(id, darwin_error(WSAGetLastError()));
      return false;
    }
    line.sent += static_cast<size_t>(n);
  }
  const channels::LineInfo info = channels::line_info(id);
  if (info.closed) {
    close(id);
    return false;
  }
  if (line.stream && info.said_end && !line.said_end) {
    shutdown(line.socket, SD_SEND);
    line.said_end = true;
  }
  line.room = info.room;
  return true;
}

// False: the line is over.
bool pull(uint32_t id, Line& line) {
  static std::vector<uint8_t> data(kPiece);
  if (!line.stream) {
    sockaddr_in from{};
    int size = sizeof from;
    const int n = recvfrom(line.socket, reinterpret_cast<char*>(data.data()), static_cast<int>(data.size()), 0,
                           reinterpret_cast<sockaddr*>(&from), &size);
    if (n < 0) return true;
    net::Endpoint source{ntohl(from.sin_addr.s_addr), ntohs(from.sin_port)};
    if (g_resolver.ip && source.ip == g_resolver.ip && source.port == net::kResolverPort) source.ip = net::kResolver;
    channels::line_give(id, data.data(), static_cast<size_t>(n), source);
    return true;
  }
  const int n = recv(line.socket, reinterpret_cast<char*>(data.data()), static_cast<int>(std::min<size_t>(line.room, data.size())), 0);
  if (n > 0) {
    channels::line_give(id, data.data(), static_cast<size_t>(n), {});
    line.room = channels::line_info(id).room;
  } else if (!n) {
    line.heard_end = true;
    channels::line_ended(id);
  } else if (WSAGetLastError() != WSAEWOULDBLOCK) {
    fail(id, darwin_error(WSAGetLastError()));
    return false;
  }
  return true;
}

void look_after(uint32_t id) {
  auto it = g_lines.find(id);
  if (it == g_lines.end()) {
    const channels::LineInfo info = channels::line_info(id);
    if (!info.exists) return;
    it = g_lines.emplace(id, Line{}).first;
    if (!open(id, it->second, info)) return;
  }
  Line& line = it->second;
  if (line.connecting && channels::line_info(id).closed) close(id);
  else push(id, line);
}

void* run(void*) {
  std::vector<WSAPOLLFD> polled;
  std::vector<uint32_t> ids;
  for (;;) {
    for (const uint32_t id : channels::take_changed_lines(channels::Host::kNetwork)) look_after(id);
    polled.assign(1, {g_bell, POLLRDNORM, 0});
    ids.assign(1, 0);
    for (const auto& [id, line] : g_lines) {
      SHORT events = 0;
      if (line.connecting || line.sent < line.out.size()) events |= POLLWRNORM;
      if (!line.connecting && !line.heard_end && line.room) events |= POLLRDNORM;
      if (!events) continue;
      polled.push_back({line.socket, events, 0});
      ids.push_back(id);
    }
    if (WSAPoll(polled.data(), static_cast<ULONG>(polled.size()), -1) <= 0) {
      Sleep(1);
      continue;
    }
    if (polled[0].revents) {
      char note[64];
      while (recv(g_bell, note, sizeof note, 0) > 0) {}
    }
    for (size_t i = 1; i < polled.size(); ++i) {
      const auto it = g_lines.find(ids[i]);
      const SHORT events = polled[i].revents;
      if (!events || it == g_lines.end()) continue;
      Line& line = it->second;
      if (line.connecting) {
        int error = 0, size = sizeof error;
        getsockopt(line.socket, SOL_SOCKET, SO_ERROR, reinterpret_cast<char*>(&error), &size);
        if (error || (events & (POLLERR | POLLHUP | POLLNVAL))) {
          fail(ids[i], darwin_error(error));
          continue;
        }
        line.connecting = false;
        channels::line_connected(ids[i]);
        push(ids[i], line);
        continue;
      }
      if ((events & POLLWRNORM) && !push(ids[i], line)) continue;
      if (events & (POLLRDNORM | POLLERR | POLLHUP)) pull(ids[i], line);
    }
  }
}

void* ring(void*) {
  for (uint32_t seen = 0;;) {
    channels::wait_changed_lines(channels::Host::kNetwork, &seen);
    ::send(g_bell, "", 1, 0);
  }
}

}  // namespace

bool start() {
  WSADATA data;
  sockaddr_in address{};
  int size = sizeof address;
  u_long on = 1;
  address.sin_family = AF_INET;
  address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
  if (WSAStartup(MAKEWORD(2, 2), &data)) return false;
  g_bell = WSASocketW(AF_INET, SOCK_DGRAM, 0, nullptr, 0, WSA_FLAG_OVERLAPPED | WSA_FLAG_NO_HANDLE_INHERIT);
  if (g_bell == INVALID_SOCKET || bind(g_bell, reinterpret_cast<sockaddr*>(&address), sizeof address) ||
      getsockname(g_bell, reinterpret_cast<sockaddr*>(&address), &size) ||
      connect(g_bell, reinterpret_cast<sockaddr*>(&address), sizeof address) || ioctlsocket(g_bell, FIONBIO, &on)) {
    logf("ikernel: no network (error %d)", WSAGetLastError());
    return false;
  }
  if (!idroid::start_kernel_thread(run) || !idroid::start_kernel_thread(ring)) return false;
  channels::go_online(channels::Host::kNetwork);
  return true;
}

}  // namespace idw::network_host
