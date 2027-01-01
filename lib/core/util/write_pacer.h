#pragma once
// Rests between flash writes. An erase or program stops both cores (ARCHITECTURE.md §4.2),
// so a file written without a pause leaves DNS and the watched tasks next to nothing: a TLS
// handshake (dns_up) then used up what was left of core 1 and the task watchdog restarted
// the board during a 3.8 MB upload (2026-12).
//
// Before the next write the task rests for as long as the last one took, so each writer leaves
// the CPUs at least half of the time (two at once can take all of it between them). Time that passed in
// between (waiting for the network) counts as rest: only what is missing is slept, and on a slow link nothing
// gets slower.

#include <cstdint>

#include "hal/clock.h"

namespace util {

// What a writer needs to rest: both or neither. sleep(ms) must block the calling task, and
// feed its watchdog.
struct Pacing {
  const hal::IClock* clock = nullptr;
  void (*sleep)(uint32_t ms) = nullptr;
};

class WritePacer {
 public:
  static constexpr uint32_t kMinSleepMs = 5;   // less is owed until it adds up (most writes fill a buffer)
  static constexpr uint32_t kMaxSleepMs = 50;  // one sleep; the caller feeds its watchdog in between
  // Rest after one very slow write. Nothing bounds the total: if all writes are slow, the
  // rests take as long as they do, and an overall deadline (5 min for a list) is reached at
  // about 160 ms per 4 KB block (~40 ms measured). Skipping rests near the deadline would
  // starve the other tasks just when the flash is slowest; failing the transfer is better.
  static constexpr uint32_t kMaxOwedMs = 1000;

  // Calls sleep(ms) as often as needed for the rest still due, then write(), and returns
  // what that returned. sleep() must block the task, not busy-wait.
  template <typename Write, typename Sleep>
  auto run(const hal::IClock& clock, Write write, Sleep sleep) -> decltype(write()) {
    rested(elapsed(clock));
    while (owedMs_ >= kMinSleepMs) {
      const uint32_t ms = owedMs_ < kMaxSleepMs ? owedMs_ : kMaxSleepMs;
      sleep(ms);
      const uint64_t slept = elapsed(clock);  // longer when busier tasks ran meanwhile
      rested(slept > ms ? slept : ms);
    }
    auto result = write();  // not const: may be move-only
    const uint64_t owed = owedMs_ + elapsed(clock);
    owedMs_ = owed < kMaxOwedMs ? static_cast<uint32_t>(owed) : kMaxOwedMs;
    return result;
  }

 private:
  // Since the last call. A difference of unsigned values: a wrapping clock is fine.
  uint64_t elapsed(const hal::IClock& clock) {
    const uint64_t now = clock.monotonicMs(), ms = now - lastMs_;
    lastMs_ = now;
    return ms;
  }
  void rested(uint64_t ms) { owedMs_ = ms < owedMs_ ? owedMs_ - static_cast<uint32_t>(ms) : 0; }

  uint64_t lastMs_ = 0;
  uint32_t owedMs_ = 0;  // rest still due for past writes
};

}  // namespace util
