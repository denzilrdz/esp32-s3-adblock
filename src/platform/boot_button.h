#pragma once
// The BOOT button (GPIO 0) while the firmware runs. Held during a reset it starts the
// chip's flashing mode instead, so recovery needs a hold after the board has started.

#include <Arduino.h>

#include "util/button_hold.h"
#include "util/pause_button.h"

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

inline bool bootButtonDown() {
  return digitalRead(0) == LOW;
}

// The short press that pauses ad blocking: only from loop(), after bootButtonHeld() has set the
// pin up. Not from the setup, where a short press has another meaning.
inline bool pauseButtonPressed(util::PauseButton& button) {
  return button.tick(digitalRead(0) == LOW, millis());
}

}  // namespace platform
