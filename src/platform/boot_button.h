#pragma once
// The BOOT button (GPIO 0) while the firmware runs. Held during a reset it starts the
// chip's flashing mode instead, so recovery needs a hold after the board has started.

#include <Arduino.h>

#include "util/button_hold.h"

namespace platform {

inline util::ButtonHold& bootButton() {
  static util::ButtonHold hold;
  return hold;
}

// Poll at least twice a second, from one task. True once per 10-30 s hold, on release.
inline bool bootButtonHeld() {
  static bool ready = false;
  if (!ready) {
    pinMode(0, INPUT_PULLUP);
    ready = true;
  }
  return bootButton().tick(digitalRead(0) == LOW, millis());
}

}  // namespace platform
