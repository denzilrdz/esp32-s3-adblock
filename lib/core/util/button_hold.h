#pragma once
// "Hold BOOT for 10 seconds, then let go", sampled from a loop. It acts on release, and
// not after a very long hold: the same line (GPIO 0) is driven by the USB bridge's DTR
// signal, so a serial tool can hold it low for as long as it is open.

#include <cstdint>

namespace util {

class ButtonHold {
 public:
  static constexpr uint32_t kMinMs = 10000;
  static constexpr uint32_t kMaxMs = 30000;
  // Samples further apart than this don't belong to one hold (the task was busy).
  static constexpr uint32_t kMaxGapMs = 1000;

  // True once, when the button is released after a hold of kMinMs to kMaxMs.
  bool tick(bool pressed, uint32_t nowMs) {
    const bool continuous = pressed_ && nowMs - lastMs_ <= kMaxGapMs;
    const uint32_t held = nowMs - sinceMs_;
    if (pressed && !continuous) sinceMs_ = nowMs;
    pressed_ = pressed;
    lastMs_ = nowMs;
    return !pressed && continuous && held >= kMinMs && held <= kMaxMs;
  }

  // Someone may be holding the button right now. Not true for a line held longer.
  bool inProgress(uint32_t nowMs) const { return pressed_ && nowMs - sinceMs_ <= kMaxMs; }

 private:
  bool pressed_ = false;
  uint32_t sinceMs_ = 0;
  uint32_t lastMs_ = 0;
};

}  // namespace util
