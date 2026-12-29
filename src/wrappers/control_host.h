// SPDX-License-Identifier: GPL-3.0-or-later

// What the command line (src/cli) asks of a running session, in the session's host.
#pragma once

namespace idw::control_host {

// Takes the root for this session. False when another one runs with it.
bool claim(const wchar_t* root);
// Answers from now on, once the kernel's parts are set up.
bool start();

}  // namespace idw::control_host