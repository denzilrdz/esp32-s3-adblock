#pragma once
// What the pause key can ask for and gets to see at /api/pause (ARCHITECTURE.md §9): a pause that
// always ends by itself, its end, and whether blocking is on. Nothing else belongs in here.

#include <cstddef>
#include <cstdint>

#include "clients/pause_timer.h"

namespace clients {

constexpr uint32_t kMaxPauseKeyMinutes = 24 * 60;  // as long as a timed pause from the dashboard may be
constexpr const char* kPauseUsage = "send blocking=off&minutes=1 to 1440, or blocking=on";  // with 400

struct PauseRequest {
  enum What : uint8_t { kBad, kPause, kResume } what;
  uint32_t minutes;  // for kPause: 1 to kMaxPauseKeyMinutes
};

// The two form fields, "" if one wasn't sent. Anything that isn't exactly one of the two requests is
// kBad: a pause without an end, or a guess at what was meant, is never the answer to a typing mistake.
PauseRequest readPauseRequest(const char* blocking, const char* minutes);

constexpr size_t kPauseJsonCap = 64;
// {"blocking":false,"secondsLeft":1790}. secondsLeft: 0 while blocking is on, null for a pause from the
// dashboard that has no end.
size_t writePauseJson(const PauseTimer::State& s, char* out, size_t cap);

}  // namespace clients
