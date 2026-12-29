// SPDX-License-Identifier: GPL-3.0-or-later

// The real network, in the session's host: for every guest socket that talks to somebody outside,
// a Winsock socket whose data goes through the socket's line (ikernel/channels.h).
#pragma once

namespace idw::network_host {

bool start();

}  // namespace idw::network_host
