#pragma once
// A short press of BOOT pauses ad blocking, if the owner turned that on (ARCHITECTURE.md §8.5).
// GPIO 0 isn't only a button: serial tools pull it through DTR, and the reset by holding it for
// 10 seconds (util::ButtonHold) begins like a press. So one counts only if the line was quiet for
// a while before it and stays quiet after it, and not right after a start.

#include <cstdint>

namespace util {

class PauseButton {
 public:
  static constexpr uint32_t kMinMs = 50;
  static constexpr uint32_t kMaxMs = 1500;
  static constexpr uint32_t kQuietMs = 2000;   // released for this long before the press
  static constexpr uint32_t kSettleMs = 500;   // and after it
  static constexpr uint32_t kStartMs = 10000;  // no press may begin sooner after the first look
  static constexpr uint32_t kMaxGapMs = 500;   // samples further apart prove nothing
  static constexpr int kMaxPauses = 6;         // in kPausesWindowMs
  static constexpr uint32_t kPausesWindowMs = 600000;

  // True once per press, kSettleMs after its end.
  bool tick(bool pressed, uint32_t nowMs) {
    if (!started_) {
      started_ = true;
      startMs_ = nowMs;
    }
    if (nowMs - startMs_ >= kStartMs) ready_ = true;  // kept: millis() wraps
    if (!seen_ || nowMs - lastMs_ > kMaxGapMs) {
      seen_ = true;
      counts_ = ended_ = false;
      pressed_ = pressed;
      sinceMs_ = nowMs;
    } else if (pressed != pressed_) {
      if (pressed) counts_ = ready_ && nowMs - sinceMs_ >= kQuietMs;
      ended_ = !pressed && counts_ && lastMs_ - sinceMs_ >= kMinMs && nowMs - sinceMs_ <= kMaxMs;
      pressed_ = pressed;
      sinceMs_ = nowMs;
    }
    lastMs_ = nowMs;
    if (!ended_ || pressed_ || nowMs - sinceMs_ < kSettleMs) return false;
    ended_ = false;
    return true;
  }

  // Before a press starts a pause. Ending one is always allowed.
  bool mayPause(uint32_t nowMs) {
    if (!pauses_ || nowMs - windowMs_ >= kPausesWindowMs) {
      windowMs_ = nowMs;
      pauses_ = 0;
    }
    if (pauses_ >= kMaxPauses) return false;
    pauses_++;
    return true;
  }

  // While the setting is off: begins again as after a start.
  void reset() { started_ = ready_ = seen_ = counts_ = ended_ = false; }

 private:
  bool started_ = false, ready_ = false, seen_ = false;
  bool pressed_ = false;
  bool counts_ = false;  // the press began after enough quiet
  bool ended_ = false;   // and ended in time: it waits for kSettleMs
  uint32_t startMs_ = 0, sinceMs_ = 0, lastMs_ = 0;
  uint32_t windowMs_ = 0;
  int pauses_ = 0;
};

}  // namespace util
