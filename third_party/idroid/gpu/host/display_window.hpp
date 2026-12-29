// SPDX-License-Identifier: GPL-3.0-or-later

// The display's window, which the library draws into: shown while a picture of the GPU's is on
// the screen, hidden while the processor draws.
#pragma once
#include <atomic>

#include "gpu-host.h"

class DisplayWindow {
 public:
  explicit DisplayWindow(const IkernelGpuOptions& options) : options_(options) {}
  uint32_t width() const { return options_.width; }
  uint32_t height() const { return options_.height; }
  HWND window() const { return options_.window; }
  void show() { set(true); }
  void hide() { set(false); }

 private:
  void set(bool on) {
    if (shown_.exchange(on) != on) options_.show(on);
  }
  const IkernelGpuOptions options_;
  std::atomic<bool> shown_{false};
};
