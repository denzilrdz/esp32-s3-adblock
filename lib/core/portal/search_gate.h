#pragma once
// When the setup page's "Search again" may use the radio. Searching takes it off the setup
// network's channel, and that network is open: anyone near can press the button, so a
// search has a time limit and a pause follows it.

#include <cstdint>

namespace portal {

class SearchGate {
 public:
  // From the request to the search: the answer has to reach the phone first.
  static constexpr uint32_t kStartDelayMs = 1000;
  // 14 channels take about 3.5 s (portal.cpp). After this the search counts as failed.
  static constexpr uint32_t kLimitMs = 8000;
  static constexpr uint32_t kPauseMs = 15000;

  enum class Step : uint8_t { kNone, kStart, kGiveUp };

  // True: a search is coming or running. False: the last one ended too short ago.
  bool request(uint32_t nowMs) {
    if (busy()) return true;
    if (searched_ && nowMs - since_ < kPauseMs) return false;
    state_ = State::kDue;
    since_ = nowMs;
    return true;
  }
  bool busy() const { return state_ != State::kIdle; }

  // Called all the time. kStart: start searching now. kGiveUp: stop, call finished().
  Step poll(uint32_t nowMs) {
    if (state_ == State::kDue && nowMs - since_ >= kStartDelayMs) {
      state_ = State::kRunning;
      since_ = nowMs;
      return Step::kStart;
    }
    if (state_ == State::kRunning && nowMs - since_ >= kLimitMs) return Step::kGiveUp;
    return Step::kNone;
  }
  void finished(uint32_t nowMs) {
    state_ = State::kIdle;
    since_ = nowMs;
    searched_ = true;
  }

 private:
  enum class State : uint8_t { kIdle, kDue, kRunning };
  State state_ = State::kIdle;
  uint32_t since_ = 0;
  bool searched_ = false;  // a search has ended before
};

}  // namespace portal
