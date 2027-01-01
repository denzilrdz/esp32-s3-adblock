#pragma once
// Brings what diag::StatusLight shows to the LED: writes only changes, repeats what failed, and
// leaves a pin dark when the light is switched off or moves to the other pin.

#include <cstdint>

#include "diag/status_light.h"
#include "hal/light_output.h"

namespace diag {

class LightDriver {
 public:
  static constexpr int kSeries = 3;          // failures in a row before the long wait
  static constexpr uint32_t kRetryMs = 400;  // one late write must not count several times
  static constexpr uint32_t kLongMs = 60000;

  explicit LightDriver(hal::ILightOutput& out) : out_(out) {}

  // As StatusLight::tick(). With mode "off" a pin that was never in use isn't touched.
  void tick(LightMode mode, uint8_t pin, bool problem, bool paused, uint32_t nowMs);
  // True once per series of failures, for the log. A series ends with a good write.
  bool takeFailed() {
    const bool was = failed_;
    failed_ = false;
    return was;
  }

 private:
  bool write(LightColor c, uint32_t nowMs);

  hal::ILightOutput& out_;
  StatusLight light_;
  uint8_t pin_ = 0;
  bool used_ = false;     // pin_ is ours, perhaps lit
  bool leaving_ = false;  // it gets dark before anything else happens
  bool known_ = false;    // the LED shows shown_. Not after a start: it keeps its colour over a restart
  bool failed_ = false, reported_ = false;
  int failures_ = 0;  // in a row
  uint32_t failedMs_ = 0;
  LightColor shown_;
};

}  // namespace diag
