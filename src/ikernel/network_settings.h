// SPDX-License-Identifier: GPL-3.0-or-later

// iOS's settings for en0. No DHCP server answers it, so its address, router and DNS server
// (ikernel/internet.h) are entered by hand.
#pragma once

namespace idw::ikernel::network_settings {

// In the session's host, before iOS starts. Only settings that wait for a DHCP server are replaced.
void prepare();

}  // namespace idw::ikernel::network_settings
