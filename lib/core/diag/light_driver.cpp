#include "diag/light_driver.h"

namespace diag {

bool LightDriver::write(LightColor c, uint32_t nowMs) {
  if (failures_ && nowMs - failedMs_ < (failures_ < kSeries ? kRetryMs : kLongMs)) return false;
  if (failures_ >= kSeries) {  // the long wait is over: a new try
    failures_ = 0;
    // A channel that lost its "done" refuses every write until it is set up again. Not right after
    // a late write: the timer task may still hold a message for what release() deletes.
    out_.release(pin_);
  }
  known_ = out_.write(pin_, c.r, c.g, c.b);
  shown_ = c;
  if (known_) {
    failures_ = 0;
    reported_ = false;
    return true;
  }
  failedMs_ = nowMs;
  if (++failures_ >= kSeries && !reported_) failed_ = reported_ = true;
  return false;
}

void LightDriver::tick(LightMode mode, uint8_t pin, bool problem, bool paused, uint32_t nowMs) {
  const LightColor c = light_.tick(mode, problem, paused, nowMs);
  if (used_ && !leaving_ && (mode == LightMode::kOff || pin != pin_)) {
    leaving_ = true;
    failures_ = 0;  // somebody changed the setting: try at once
  }
  if (leaving_) {
    if (!(known_ && shown_ == LightColor{}) && !write({}, nowMs)) return;
    out_.release(pin_);
    used_ = leaving_ = known_ = false;
  }
  if (mode == LightMode::kOff) return;
  pin_ = pin;
  used_ = true;
  if (!known_ || !(c == shown_)) write(c, nowMs);
}

}  // namespace diag
