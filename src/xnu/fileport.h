// SPDX-License-Identifier: GPL-3.0-or-later

// Files carried by Mach ports: the port's data is a parcel (ikernel/parcels.h).
#pragma once
#include <cstdint>

namespace idroid::fileport {

inline void collect() {}
void port_gone(uint64_t parcel);

}  // namespace idroid::fileport
