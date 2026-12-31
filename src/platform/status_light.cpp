#include "platform/status_light.h"

namespace platform {

namespace {
constexpr uint32_t kTickHz = 10000000;  // 0.1 us
constexpr uint32_t kWriteTimeoutMs = 10;
constexpr int kMaxFailures = 3;  // the core logs each one
}  // namespace

StatusLight& statusLight() {
  static StatusLight light;
  return light;
}

bool StatusLight::write(uint8_t pin, diag::LightColor c) {
  static rmt_data_t bits[24];  // static: after a timeout the peripheral may still read it
  if (!rmtInit(pin, RMT_TX_MODE, RMT_MEM_NUM_BLOCKS_1, kTickHz)) return false;
  const uint32_t grb = static_cast<uint32_t>(c.g) << 16 | static_cast<uint32_t>(c.r) << 8 | c.b;
  for (int i = 0; i < 24; i++) {
    const bool one = grb >> (23 - i) & 1;
    bits[i].level0 = 1;
    bits[i].duration0 = one ? 8 : 4;
    bits[i].level1 = 0;
    bits[i].duration1 = one ? 4 : 8;
  }
  return rmtWrite(pin, bits, 24, kWriteTimeoutMs);
}

void StatusLight::release() {
  const uint8_t pin = active_ & 0xFF;
  if (known_ && !(shown_ == diag::LightColor{})) write(pin, {});
  rmtDeinit(pin);
  pinMode(pin, INPUT_PULLDOWN);  // a floating line could light it again
}

void StatusLight::tick(bool problem, bool paused) {
  const uint16_t wanted = wanted_.load();
  if (wanted != active_) {
    const bool leaves = (active_ ^ wanted) & 0xFF || modeOf(wanted) == diag::LightMode::kOff;
    if (leaves && modeOf(active_) != diag::LightMode::kOff) release();
    if (leaves) known_ = false;
    active_ = wanted;
    failures_ = 0;
  }
  const diag::LightColor c = light_.tick(modeOf(active_), problem, paused, millis());
  if (modeOf(active_) == diag::LightMode::kOff || (known_ && c == shown_) || failures_ >= kMaxFailures)
    return;
  known_ = write(active_ & 0xFF, c);
  shown_ = c;
  if (!known_) failures_++;
}

}  // namespace platform
