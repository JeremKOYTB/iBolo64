// SPDX-License-Identifier: GPL-3.0-or-later

// Open files on their way between processes, in messages of local sockets and in Mach ports. The
// session's first process keeps a handle to each.
#pragma once
#include <cstdint>

#include "ikernel/file_table.h"

namespace idw::ikernel::parcels {

// In every process, in the session's order.
void init();

int make(const files::File& file, uint32_t* parcel);  // 0 or a Darwin errno
int open(uint32_t parcel, files::FileRef* file);      // the parcel stays
void drop(uint32_t parcel);

}  // namespace idw::ikernel::parcels
