#ifdef ADBLOCK_PROFILE
#include <Arduino.h>

#include "platform/perf_profile.h"

namespace platform {
namespace perf {

void writeLine(const char* line, int n, size_t capacity) {
  if (n > 0 && static_cast<size_t>(n) < capacity)
    Serial.write(reinterpret_cast<const uint8_t*>(line), static_cast<size_t>(n));
}

}  // namespace perf
}  // namespace platform
#endif
