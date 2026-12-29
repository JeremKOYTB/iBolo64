// SPDX-License-Identifier: GPL-3.0-or-later
//
// Numbers and layouts are XNU's (bsd/net/necp.h); the answers follow iDroid's kernel/bsd_net.cpp
// (GPL-3.0-or-later).

#define _CRT_RAND_S
#include "ikernel/necp.h"

#include <stdlib.h>
#include <windows.h>

#include <algorithm>
#include <array>
#include <cstring>
#include <vector>

#include "base/log.h"
#include "ikernel/file_table.h"
#include "ikernel/internet.h"
#include "kernel/gen/trap_names.inc"
#include "vm/guest_space.h"
#include "xnu/fd_events.h"

namespace idw::ikernel::necp {

using Id = std::array<uint8_t, 16>;
struct Client {
  Id id;
  bool read;
  std::vector<uint8_t> parameters;
};
struct Flow {
  Id id, client;
};
struct State {
  SRWLOCK lock = SRWLOCK_INIT;
  std::vector<Client> clients;
  std::vector<Flow> flows;
};

namespace {

using files::Result;
namespace space = guest_space;
namespace net = internet;

constexpr int kEnoent = 2, kEbadf = 9, kEfault = 14, kEinval = 22, kErange = 34, kEnotsup = 45;
constexpr uint32_t kGeneration = 1;
enum Action : uint64_t {
  kAdd = 1, kRemove = 2, kParameters = 3, kResult = 4, kInterface = 9, kUpdated = 16, kAddFlow = 17, kRemoveFlow = 18,
  kClaim = 19, kUpdatedFinal = 26,
};

Id fresh_id(bool flow) {
  Id id;
  for (size_t i = 0; i < id.size(); i += 4) {
    unsigned word;
    rand_s(&word);
    memcpy(&id[i], &word, sizeof word);
  }
  id[9] = static_cast<uint8_t>((id[9] & ~1) | flow);
  return id;
}

// A client's result: values with a type of one byte and a size of four.
std::vector<uint8_t> result_of(const Client& client) {
  std::vector<uint8_t> out;
  const auto put = [&](uint8_t type, const void* value, uint32_t size) {
    const size_t at = out.size();
    out.resize(at + 5 + size);
    out[at] = type;
    memcpy(&out[at + 1], &size, sizeof size);
    memcpy(&out[at + 5], value, size);
  };
  const uint32_t flags = 0x100024;  // has IPv4, satisfied, the global Internet
  const uint32_t pass = 1, index = net::kEthernetIndex, mtu = net::kEthernetMtu, interface[2] = {kGeneration, index};
  put(7, &flags, sizeof flags);
  put(1, client.id.data(), 16);
  put(2, &pass, sizeof pass);
  put(5, &index, sizeof index);
  put(10, &mtu, sizeof mtu);
  put(8, interface, sizeof interface);
  return out;
}

Result copy_interface(const uint64_t* a) {
  struct {
    char name[24];
    uint32_t index, generation, type, delegate, flags, mtu;
  } out{};
  static_assert(sizeof out == 48);
  uint32_t index;
  if (!a[2] || a[3] != sizeof index || a[5] < sizeof out) return {kEinval};
  if (!space::copy_in(&index, a[2], sizeof index)) return {kEfault};
  if (index == net::kEthernetIndex) {
    memcpy(out.name, "en0", 4);
    out.type = 2;        // wired
    out.flags = 0x1400;  // IPv4 can be routed, and names resolved
    out.mtu = net::kEthernetMtu;
  } else if (index == net::kLoopbackIndex) {
    memcpy(out.name, "lo0", 4);
    out.type = 1;
    out.mtu = net::kLoopbackMtu;
  } else {
    return {kEnoent};
  }
  out.index = index;
  out.generation = kGeneration;
  return {space::copy_out(a[4], &out, sizeof out) ? 0 : kEfault};
}

// (descriptor, action, id, its size, buffer, its size)
Result act(State& state, const uint64_t* a) {
  const uint64_t action = a[1], id_at = a[2], buffer = a[4], size = a[5];
  if (action == kInterface) return copy_interface(a);
  const bool copies = action == kResult || action == kUpdated || action == kUpdatedFinal;
  if (copies && id_at && a[3] != sizeof(Id)) return {kErange};
  if (!copies && (!id_at || a[3] != sizeof(Id))) return {kEinval};
  Id id{};
  if (action != kAdd && id_at && !space::copy_in(id.data(), id_at, sizeof id)) return {kEfault};
  files::Guard guard(state.lock);
  const auto client = std::find_if(state.clients.begin(), state.clients.end(), [&](const Client& c) {
    return copies && id == Id{} ? !c.read : c.id == id;  // no id: any that has news
  });
  const bool found = client != state.clients.end();
  switch (action) {
    case kAdd: {
      constexpr uint64_t kMostParameters = 2048;
      if (!size || size > kMostParameters) return {kEinval};
      Client c{fresh_id(false), false, std::vector<uint8_t>(size)};
      if (!space::copy_in(c.parameters.data(), buffer, size) || !space::copy_out(id_at, c.id.data(), sizeof c.id)) return {kEfault};
      state.clients.push_back(std::move(c));
      return {};
    }
    case kRemove:
      if (!found) return {kEnoent};
      std::erase_if(state.flows, [&](const Flow& f) { return f.client == id; });
      state.clients.erase(client);
      return {};
    case kParameters:
      if (!found) return {kEnoent};
      if (size < client->parameters.size()) return {kEinval};
      if (!space::copy_out(buffer, client->parameters.data(), client->parameters.size())) return {kEfault};
      return {0, client->parameters.size()};
    case kResult: case kUpdated: case kUpdatedFinal: {
      if (!size || !buffer) return {kEinval};
      if (!found) return {kEnoent};
      if (action != kResult && client->read) return {};
      const std::vector<uint8_t> out = result_of(*client);
      if (size < out.size()) return {kEinval};
      if (!space::copy_out(buffer, out.data(), out.size())) return {kEfault};
      client->read = true;
      return {0, out.size()};
    }
    case kAddFlow: {
      constexpr uint64_t kFlowId = 16, kLeast = 36;
      if (size < kLeast) return {kEinval};
      if (!found) return {kEnoent};
      const Flow flow{fresh_id(true), id};
      if (!space::copy_out(buffer + kFlowId, flow.id.data(), sizeof flow.id)) return {kEfault};
      state.flows.push_back(flow);
      return {};
    }
    case kRemoveFlow: std::erase_if(state.flows, [&](const Flow& f) { return f.id == id; }); return {};
    case kClaim: return {kEnoent};  // no process offers its clients to another
    default: logf("ikernel: missing NECP action %llu", static_cast<unsigned long long>(action)); return {kEnotsup};
  }
}

}  // namespace

bool readable(State& state) {
  files::Guard guard(state.lock);
  return std::any_of(state.clients.begin(), state.clients.end(), [](const Client& c) { return !c.read; });
}

bool call(int number, const uint64_t* a, Result* result) {
  switch (number) {
    case idroid::gen::B_necp_open: {
      auto file = std::make_shared<files::File>();
      file->kind = files::Kind::kNetworkPaths;
      file->paths = std::make_shared<State>();
      *result = files::install(std::move(file), true);
      return true;
    }
    case idroid::gen::B_necp_client_action: {
      const files::FileRef file = files::file_of(a[0]);
      if (!file || file->kind != files::Kind::kNetworkPaths) {
        *result = {kEbadf};
        return true;
      }
      *result = act(*file->paths, a);
      idroid::fd_events::changed();
      return true;
    }
    default: return false;
  }
}

}  // namespace idw::ikernel::necp
