#include "platform/status_light.h"

namespace platform {

namespace {
constexpr uint32_t kTickHz = 10000000;  // 0.1 us
constexpr uint32_t kWriteTimeoutMs = 10;
}  // namespace

StatusLight& statusLight() {
  static StatusLight light;
  return light;
}

// Not the rgbLedWrite of the core: it waits without a limit. Flash writes delay the interrupt that ends the
// wait.
bool Ws2812::write(uint8_t pin, uint8_t r, uint8_t g, uint8_t b) {
  static rmt_data_t bits[24];  // static: after a timeout the peripheral may still read it
  if (!rmtInit(pin, RMT_TX_MODE, RMT_MEM_NUM_BLOCKS_1, kTickHz)) return false;
  const uint32_t grb = static_cast<uint32_t>(g) << 16 | static_cast<uint32_t>(r) << 8 | b;
  for (int i = 0; i < 24; i++) {
    const bool one = grb >> (23 - i) & 1;
    bits[i].level0 = 1;
    bits[i].duration0 = one ? 8 : 4;
    bits[i].level1 = 0;
    bits[i].duration1 = one ? 4 : 8;
  }
  return rmtWrite(pin, bits, 24, kWriteTimeoutMs);
}

void Ws2812::release(uint8_t pin) {
  rmtDeinit(pin);
  pinMode(pin, INPUT_PULLDOWN);  // a floating line could light it again
}

}  // namespace platform
