// SPDX-License-Identifier: GPL-3.0-or-later

// What is known of a guest program that ends because of a fault or an abort.
#pragma once
#include <cstdint>

namespace idw {
class GuestCpu;
}

namespace idw::ikernel::crash_report {

// Logs the messages that its libraries left for a crash report, and the calls of `cpu`'s thread.
void write(GuestCpu& cpu);

}  // namespace idw::ikernel::crash_report
