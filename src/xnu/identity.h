// SPDX-License-Identifier: GPL-3.0-or-later

// Which system runs: always an iPhone 14's with iOS 27.2.1.
#pragma once
#include <cstdint>

namespace idroid::identity {

struct Identity {
  const char* machine = "iPhone14,7";
  uint32_t panel_width = 1170, panel_height = 2532, panel_ppi = 460;
};
inline const Identity& get() {
  static constexpr Identity kIdentity;
  return kIdentity;
}
inline unsigned display_scale() { return 3; }

inline bool phone() { return true; }
inline bool ios() { return true; }
inline bool mac() { return false; }
inline bool tv() { return false; }
inline bool homeview() { return false; }

}  // namespace idroid::identity
