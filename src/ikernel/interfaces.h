// SPDX-License-Identifier: GPL-3.0-or-later

// What the guest is told of its network interfaces and routes: lo0 and en0 (ikernel/internet.h).
#pragma once
#include <cstdint>
#include <vector>

namespace idw::ikernel::interfaces {

// ioctl() of a socket on an interface; 0 or a Darwin errno.
int control(uint32_t request, uint64_t argument);

// sysctl() below CTL_NET. False: there is no such variable.
bool query(const int* id, uint64_t count, std::vector<uint8_t>* out);

}  // namespace idw::ikernel::interfaces
