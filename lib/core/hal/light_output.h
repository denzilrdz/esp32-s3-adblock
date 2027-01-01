#pragma once
// One addressable LED on a pin. src/platform/status_light.cpp drives a WS2812 with it.

#include <cstdint>

namespace hal {

class ILightOutput {
 public:
  virtual ~ILightOutput() = default;
  // False if it failed or wasn't done in time: what the LED shows is unknown then.
  virtual bool write(uint8_t pin, uint8_t r, uint8_t g, uint8_t b) = 0;
  virtual void release(uint8_t pin) = 0;  // frees the pin; the next write() sets it up again
};

}  // namespace hal
