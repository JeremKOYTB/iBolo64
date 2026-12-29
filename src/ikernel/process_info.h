// SPDX-License-Identifier: GPL-3.0-or-later

// proc_info(): what libproc tells of processes.
#pragma once
#include <cstdint>

#include "ikernel/files.h"

namespace idw::ikernel {

files::Result process_info(const uint64_t* a);

}  // namespace idw::ikernel
