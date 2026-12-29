// SPDX-License-Identifier: GPL-3.0-or-later

// The phone's battery is the computer's. One without a battery is a phone on its charger.
#include "kernel/battery.h"

#include <windows.h>

namespace idroid::battery {

bool enabled() { return true; }

bool current(Report* out, int64_t* full_charge) {
  constexpr int32_t kDischarging = 3, kOnCharger = 1;
  constexpr BYTE kUnknown = 255, kNoBattery = 128, kCharging = 8;
  SYSTEM_POWER_STATUS s;
  const bool battery = GetSystemPowerStatus(&s) && s.BatteryFlag != kUnknown && !(s.BatteryFlag & kNoBattery) &&
                       s.BatteryLifePercent <= 100;
  *full_charge = 0;  // not known
  *out = {100, kStatusFull, kOnCharger, 1, 250, 4200, 0, -1, -1};
  if (!battery) return true;
  out->percent = s.BatteryLifePercent;
  out->plugged = s.ACLineStatus == 1 ? kOnCharger : 0;
  out->status = s.BatteryFlag & kCharging ? kStatusCharging : out->plugged ? kStatusFull : kDischarging;
  return true;
}

// Changes are not told yet: a client sees them when it asks.
uint64_t add_interest(uint32_t, const uint64_t*, uint64_t) { return 0; }

}  // namespace idroid::battery
