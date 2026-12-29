// SPDX-License-Identifier: GPL-3.0-or-later

// The kernel's variables.
#pragma once
#include <cstdint>
#include <string>

#include "ikernel/files.h"

namespace idw::ikernel::sysctl {

// Called once, in the first process, after shm::init().
void init();

// kern.bootsessionuuid.
std::string boot_session();

// sysctl(name, namelen, old, oldlen, new, newlen) and sysctlbyname().
files::Result by_number(const uint64_t* a);
files::Result by_name(const uint64_t* a);

}  // namespace idw::ikernel::sysctl
