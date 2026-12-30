#include "family/schedule.h"

#include <algorithm>

namespace family {

namespace {

constexpr int64_t kDay = 86400;
constexpr int kDaysAhead = 8;

int64_t offsetAt(const hal::IClock& clock, int64_t t) {
  return util::unixFromCivil(clock.localTimeAt(t), 0) - t;
}

}  // namespace

int64_t momentOf(const util::CivilTime& day, uint16_t minute, const hal::IClock& clock) {
  util::CivilTime c = day;
  c.hour = minute / 60;
  c.minute = minute % 60;
  c.second = 0;
  const int64_t asUtc = util::unixFromCivil(c, 0);
  // No zone changes its clock twice within these two days.
  const int64_t before = offsetAt(clock, asUtc - kDay), after = offsetAt(clock, asUtc + kDay);
  const int64_t early = asUtc - before;
  if (before == after || offsetAt(clock, early) == before) return early;
  const int64_t late = asUtc - after;
  if (offsetAt(clock, late) == after) return late;
  // Skipped: the change is after `late` and not after `early`.
  int64_t lo = late, hi = early;
  while (hi - lo > 1) {
    const int64_t mid = lo + (hi - lo) / 2;
    (offsetAt(clock, mid) == after ? hi : lo) = mid;
  }
  return hi;
}

BedtimeState bedtimeAt(const Bedtime* windows, size_t count, const hal::IClock& clock, int64_t now) {
  BedtimeState s;
  s.checkAt = now + 3600;
  const util::CivilTime today = clock.localTimeAt(now);
  int64_t end = now;
  // Each round goes on from the end of a window into the next one, if that has begun by then.
  // In order of the days a window is met before the one that follows it, or in the next round.
  for (bool longer = true; longer;) {
    longer = false;
    for (int d = -2; d <= kDaysAhead; d++) {
      const util::CivilTime day = util::addDays(today, d);
      const unsigned bit = 1u << util::weekday(day);
      for (size_t i = 0; i < count; i++) {
        const Bedtime& w = windows[i];
        if (!w.valid() || !(w.days & bit)) continue;
        const int64_t from = momentOf(day, w.start, clock);
        const int64_t to = momentOf(w.end > w.start ? day : util::addDays(day, 1), w.end, clock);
        if (from <= end && to > end) {
          end = to;
          longer = true;
        } else if (from > now && to > from) {
          s.checkAt = std::min(s.checkAt, from);
        }
      }
    }
  }
  if (end == now) return s;
  s.active = true;
  s.until = end - now > 7 * kDay ? 0 : end;
  s.checkAt = std::min(end, now + 3600);
  return s;
}

}  // namespace family
