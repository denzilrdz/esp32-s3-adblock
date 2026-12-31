#pragma once
// The WS2812 light of a DevKitC-1, driven through the core's RMT functions: the peripheral sends
// the 30 microseconds by itself, so nothing here holds up DNS. Off by default, and then the pin is
// never touched. Not rgbLedWrite(): it waits without a limit.

#include <Arduino.h>

#include <atomic>

#include "diag/status_light.h"

namespace platform {

class StatusLight {
 public:
  // Any task: from the settings.
  void configure(diag::LightMode mode, uint8_t pin) {
    wanted_.store(static_cast<uint16_t>(static_cast<unsigned>(mode) << 8 | pin));
  }
  bool used() const { return modeOf(wanted_.load()) != diag::LightMode::kOff; }

  // One task at a time: setup() until the Wi-Fi is up, then the Wi-Fi supervisor. At least twice a
  // second. Writes only when the colour changes.
  void tick(bool problem, bool paused);

 private:
  static diag::LightMode modeOf(uint16_t v) { return static_cast<diag::LightMode>(v >> 8); }
  static bool write(uint8_t pin, diag::LightColor c);
  void release();

  std::atomic<uint16_t> wanted_{diag::kLightPin};
  uint16_t active_ = diag::kLightPin;  // the setting that `shown_` belongs to
  bool known_ = false;                 // it keeps its colour over a restart
  int failures_ = 0;
  diag::LightColor shown_;
  diag::StatusLight light_;
};

StatusLight& statusLight();

}  // namespace platform
