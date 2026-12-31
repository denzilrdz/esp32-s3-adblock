#include "diag/status_light.h"

#include <cstring>
#include <initializer_list>

namespace diag {

const char* lightModeName(LightMode m) {
  switch (m) {
    case LightMode::kProblems: return "problems";
    case LightMode::kAlways: return "always";
    case LightMode::kOff: break;
  }
  return "off";
}

bool parseLightMode(const char* s, LightMode& out) {
  for (const LightMode m : {LightMode::kOff, LightMode::kProblems, LightMode::kAlways})
    if (!strcmp(s, lightModeName(m))) return out = m, true;
  return false;
}

bool anyUpstreamUsable(const upstream::UpstreamStatus* status, size_t count) {
  for (size_t i = 0; i < count; i++)
    if (status[i].state != upstream::HealthState::kDown && status[i].state != upstream::HealthState::kProbing)
      return true;
  return false;
}

LightColor StatusLight::tick(LightMode mode, bool problem, bool paused, uint32_t nowMs) {
  if (!problem) {
    wrong_ = wrongLong_ = false;
    wasWell_ = true;
  } else if (!wrong_) {
    wrong_ = true;
    wrongSinceMs_ = nowMs;
  } else if (nowMs - wrongSinceMs_ >= kProblemAfterMs) {
    wrongLong_ = true;
  }
  const State next = wrongLong_  ? State::kProblem
                     : !wasWell_ ? State::kStarting
                     : paused    ? State::kPaused
                                 : State::kWorking;
  const uint32_t half = next == State::kProblem ? kProblemHalfMs : next == State::kPaused ? kPausedHalfMs : 0;
  if (next != state_) {
    state_ = next;
    lit_ = true;
    changedMs_ = nowMs;
  } else if (half && nowMs - changedMs_ >= half - 100) {  // the steps are never exact
    lit_ = !lit_;
    changedMs_ = nowMs;
  }
  if (mode == LightMode::kOff || (mode == LightMode::kProblems && state_ != State::kProblem)) return {};
  switch (state_) {
    case State::kWorking: return kLightWorking;
    case State::kPaused: return lit_ ? kLightPaused : LightColor{};
    case State::kProblem: return lit_ ? kLightProblem : LightColor{};
    case State::kStarting: break;
  }
  return {};
}

}  // namespace diag
