#pragma once
// The WS2812 light of a DevKitC-1, driven through the core's RMT functions: the peripheral sends
// the 30 microseconds by itself, so nothing here holds up DNS. Off by default, and then the pin is
// never touched. When to write what: diag::LightDriver.

#include <Arduino.h>

#include <atomic>

#include "diag/light_driver.h"

namespace platform {

class Ws2812 final : public hal::ILightOutput {
 public:
  bool write(uint8_t pin, uint8_t r, uint8_t g, uint8_t b) override;
  void release(uint8_t pin) override;
};

class StatusLight {
 public:
  // Any task: from the settings.
  void configure(diag::LightMode mode, uint8_t pin) {
    wanted_.store(static_cast<uint16_t>(static_cast<unsigned>(mode) << 8 | pin));
  }
  bool used() const { return modeOf(wanted_.load()) != diag::LightMode::kOff; }

  // One task at a time: setup() until the Wi-Fi is up, then the Wi-Fi supervisor. At least twice a
  // second.
  void tick(bool problem, bool paused) {
    const uint16_t wanted = wanted_.load();
    driver_.tick(modeOf(wanted), wanted & 0xFF, problem, paused, millis());
  }
  bool takeFailed() { return driver_.takeFailed(); }  // the same task

 private:
  static diag::LightMode modeOf(uint16_t v) { return static_cast<diag::LightMode>(v >> 8); }

  std::atomic<uint16_t> wanted_{diag::kLightPin};
  Ws2812 led_;
  diag::LightDriver driver_{led_};
};

StatusLight& statusLight();

}  // namespace platform
