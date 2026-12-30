#pragma once
// Bedtimes: windows of a week in local time. Every window becomes two moments (Unix seconds)
// first, so nights with a clock change, half-hour zones and overlapping windows need no rules of
// their own:
//  - a time that the clock skips (spring) is the moment it jumps;
//  - a time that comes twice (autumn) is the first of the two.
//
// Not for the DNS hot path: local times cost a few µs each, and one answer needs up to 800 of them.
// The owner asks again at `checkAt`.

#include <cstddef>
#include <cstdint>

#include "hal/clock.h"

namespace family {

constexpr uint16_t kDayMinutes = 24 * 60;
constexpr size_t kMaxWindows = 8;

struct Bedtime {
  uint8_t days = 0;    // bit 0 = Sunday .. bit 6 = Saturday: the days it starts on
  uint16_t start = 0;  // minutes after midnight
  uint16_t end = 0;    // not after `start`: on the next day. The same: 24 hours by the clock

  bool valid() const { return days && days < 0x80 && start < kDayMinutes && end < kDayMinutes; }
};

struct BedtimeState {
  bool active = false;
  int64_t until = 0;    // active: when it ends, next windows included; 0 = not within a week
  int64_t checkAt = 0;  // nothing changes before; at most an hour away (the zone can be edited)
};

// `now` must be a synced time, `count` at most kMaxWindows.
BedtimeState bedtimeAt(const Bedtime* windows, size_t count, const hal::IClock& clock, int64_t now);

// The first moment of the date of `day` at which the local clock shows `minute` or later.
int64_t momentOf(const util::CivilTime& day, uint16_t minute, const hal::IClock& clock);

}  // namespace family
