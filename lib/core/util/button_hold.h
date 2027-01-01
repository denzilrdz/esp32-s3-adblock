#pragma once
// The BOOT button, sampled from a loop: "hold it for 10 seconds, then let go", and "press it
// once". Both act on release. The same line (GPIO 0) is driven by the USB bridge's DTR signal,
// so a serial tool can hold it low for as long as it is open: a very long hold means nothing.

#include <cstdint>

namespace util {

class ButtonHold {
 public:
  static constexpr uint32_t kMinMs = 10000;
  static constexpr uint32_t kMaxMs = 30000;
  static constexpr uint32_t kShortMinMs = 50;  // between two samples: no bounce
  static constexpr uint32_t kShortMaxMs = 3000;
  // Samples further apart than this don't belong to one hold (the task was busy). The line
  // may have been low all that time: it counts again once it was seen released.
  static constexpr uint32_t kMaxGapMs = 1000;

  // True once, when the button is released after a hold of kMinMs to kMaxMs.
  bool tick(bool pressed, uint32_t nowMs) {
    if (pressed_ && nowMs - lastMs_ > kMaxGapMs) ignore_ = true;
    const bool ends = pressed_ && !pressed && !ignore_;
    const uint32_t held = nowMs - sinceMs_;
    if (ends && seenReleased_ && lastMs_ - sinceMs_ >= kShortMinMs && held <= kShortMaxMs) {
      short_ = true;
      shortMs_ = sinceMs_;
    }
    if (pressed && !pressed_) sinceMs_ = nowMs;
    if (!pressed) {
      ignore_ = false;
      seenReleased_ = true;
    }
    pressed_ = pressed;
    lastMs_ = nowMs;
    return ends && held >= kMinMs && held <= kMaxMs;
  }

  // True once after a press of kShortMinMs to kShortMaxMs that began while this was looking.
  // `beganMs` gets when it was pressed.
  bool takeShortPress(uint32_t* beganMs = nullptr) {
    const bool was = short_;
    short_ = false;
    if (was && beganMs) *beganMs = shortMs_;
    return was;
  }

  // Someone may be holding the button right now. Not true for a line held longer.
  bool inProgress(uint32_t nowMs) const { return pressed_ && nowMs - sinceMs_ <= kMaxMs; }

 private:
  bool pressed_ = false, seenReleased_ = false, ignore_ = false, short_ = false;
  uint32_t sinceMs_ = 0;
  uint32_t lastMs_ = 0;
  uint32_t shortMs_ = 0;
};

}  // namespace util
