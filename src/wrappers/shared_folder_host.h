// SPDX-License-Identifier: GPL-3.0-or-later

// Tells iOS of changes in the folder it shares with Windows (cli/share.h), whoever makes them, so
// that an open view of the folder shows them.
#pragma once

namespace idw::shared_folder_host {

bool start();

}  // namespace idw::shared_folder_host