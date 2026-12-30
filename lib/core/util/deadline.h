#pragma once
// One overall time limit for work that arrives in pieces from the network, where a
// per-read timeout is not enough: a client sending a trickle resets that every time.

#include <cstdint>

#include "hal/clock.h"

namespace util {

class Deadline {
 public:
  explicit Deadline(uint32_t budgetMs) : budgetMs_(budgetMs) {}

  // Starts the limit. While it runs, further calls change nothing, so work made of
  // several parts can't extend it. stop() ends it.
  void start(const hal::IClock& clock) {
    if (running_) return;
    running_ = true;
    startMs_ = clock.monotonicMs();
  }
  void stop() { running_ = false; }

  // More than the budget has passed since start(). Elapsed time is a difference of
  // unsigned values, so a wrapping clock is fine (as in send_deadline.h).
  bool expired(const hal::IClock& clock) const {
    return running_ && clock.monotonicMs() - startMs_ > budgetMs_;
  }

 private:
  uint32_t budgetMs_;
  bool running_ = false;
  uint64_t startMs_ = 0;
};

}  // namespace util
