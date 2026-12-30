#pragma once
// A start that never gets Wi-Fi going (ARCHITECTURE.md §4.3). In 2026-12 long custom rules
// had used up the internal RAM and WiFi.mode() never returned: no DNS, no dashboard, no BOOT
// button, and the same after every power cycle.
//
// setup() leaves a mark in RTC memory before it loads the user's lists, and clears it once
// the radio runs. A timer restarts a start that hangs in between; the next one finds the
// mark and is "lean": it leaves the custom rules on flash. Only one restart: if a lean start
// hangs too, the rules are not the cause and another restart would change nothing.

#include <cstdint>

#include "diag/restart.h"

namespace diag {

// Far above the slowest good start (the largest list is checked and loaded in ~10 s).
// Waiting for a router isn't part of it: the radio runs by then.
constexpr uint32_t kHungStartMs = 120000;

// `mark`: the last start never got to the radio. It counts after a restart or a crash; a
// power cycle or the reset button starts normally again (RTC memory may hold garbage).
inline bool leanStart(ResetCause cause, bool mark) {
  return mark && (cause == ResetCause::kSoftware || isCrash(cause));
}

// Whether the timer should restart the board. Not while an update is unconfirmed: any
// restart rolls that back, and kOtaBootGuardMs decides about it.
inline bool restartHungStart(bool lean, bool updatePending) {
  return !lean && !updatePending;
}

}  // namespace diag
