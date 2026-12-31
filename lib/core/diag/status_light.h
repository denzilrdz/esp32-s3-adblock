#pragma once
// What the light on the board shows (ARCHITECTURE.md §8.6). Three states that differ without their
// colour: steady = working, slow blink = paused, quick blink = nothing works or nothing is blocked.

#include <cstddef>
#include <cstdint>

#include "upstream/forwarder.h"

namespace diag {

enum class LightMode : uint8_t { kOff, kProblems, kAlways };

const char* lightModeName(LightMode m);  // "off", "problems", "always"
bool parseLightMode(const char* s, LightMode& out);

// 48 on the first ESP32-S3-DevKitC-1, 38 on its version 1.1. No other pin: 35 to 37 are the PSRAM's,
// and whatever else is wired to a board must not get this signal.
constexpr uint8_t kLightPin = 48;
constexpr uint8_t kLightPinNewer = 38;
constexpr bool validLightPin(uint32_t pin) {
  return pin == kLightPin || pin == kLightPinNewer;
}

struct LightColor {
  uint8_t r = 0, g = 0, b = 0;
  bool operator==(const LightColor& o) const { return r == o.r && g == o.g && b == o.b; }
};
// At most 5 % of full brightness: it may stand in a bedroom.
constexpr LightColor kLightWorking{0, 6, 2};
constexpr LightColor kLightPaused{8, 4, 0};
constexpr LightColor kLightProblem{12, 0, 0};

// What makes the light say "problem": only that names aren't answered or ads aren't blocked. What
// the dashboard also reports (a weak signal, an old list, plain DNS) is no reason to blink.
struct LightFacts {
  bool wifi = false;
  bool dns = false;       // port 53 answers
  bool upstream = false;  // anyUpstreamUsable()
  bool list = false;      // there is a blocklist, or it is being loaded
  bool storage = false;   // rules and settings could be read
  bool problem() const { return !(wifi && dns && upstream && list && storage); }
};
// At least one DNS provider, encrypted or not, that isn't known to be down.
bool anyUpstreamUsable(const upstream::UpstreamStatus* status, size_t count);

class StatusLight {
 public:
  static constexpr uint32_t kProblemAfterMs = 10000;  // a Wi-Fi drop of a few seconds is none
  static constexpr uint32_t kPausedHalfMs = 2000;
  static constexpr uint32_t kProblemHalfMs = 500;

  // Called at least twice a second, by one task. Dark until it is known whether all is well.
  LightColor tick(LightMode mode, bool problem, bool paused, uint32_t nowMs);

 private:
  enum class State : uint8_t { kStarting, kWorking, kPaused, kProblem };

  State state_ = State::kStarting;
  bool wasWell_ = false;
  bool wrong_ = false, wrongLong_ = false;
  bool lit_ = true;
  uint32_t wrongSinceMs_ = 0;
  uint32_t changedMs_ = 0;
};

}  // namespace diag
