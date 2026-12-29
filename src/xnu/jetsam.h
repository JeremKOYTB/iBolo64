// SPDX-License-Identifier: GPL-3.0-or-later

// Ends idle processes when the computer runs short of memory, as iOS does itself.
#pragma once

namespace idroid::jetsam {

// To be called about once a second, by the session's first process.
void look();

}  // namespace idroid::jetsam
