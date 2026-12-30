// Bedtimes against a check by the minute, in zones with awkward clock changes.

#include <unity.h>

#include <initializer_list>

#include "fakes/fake_clock.h"
#include "family/schedule.h"
#include "family_tests.h"

using family::Bedtime;
using family::BedtimeState;

namespace {

constexpr int64_t kHour = 3600;
constexpr uint8_t kEveryDay = 0x7F, kSunday = 1, kFriday = 1 << 5, kSaturday = 1 << 6;

constexpr uint16_t at(int h, int m = 0) {
  return static_cast<uint16_t>(h * 60 + m);
}
int64_t utc(int y, int mo, int d, int h, int mi = 0) {
  util::CivilTime t;
  t.year = y, t.month = mo, t.day = d, t.hour = h, t.minute = mi;
  return util::unixFromCivil(t, 0);
}

// 2026-03-29 01:00 UTC: 2:00 -> 3:00. 2026-10-25 01:00 UTC: 3:00 -> 2:00.
int32_t berlin(int64_t t) {
  return t >= utc(2026, 3, 29, 1) && t < utc(2026, 10, 25, 1) ? 7200 : 3600;
}
// Half an hour. 2026-04-04 15:00 UTC: 2:00 -> 1:30. 2026-10-03 15:30 UTC: 2:00 -> 2:30.
int32_t lordHowe(int64_t t) {
  return t >= utc(2026, 4, 4, 15) && t < utc(2026, 10, 3, 15, 30) ? 37800 : 39600;
}
// The clock jumps at midnight, 0:00 -> 1:00 (as Beirut): 2026-03-28 22:00 UTC.
int32_t midnight(int64_t t) {
  return t >= utc(2026, 3, 28, 22) && t < utc(2026, 10, 24, 21) ? 10800 : 7200;
}
int32_t kolkata(int64_t) {
  return 19800;
}

BedtimeState state(const Bedtime& w, int64_t now, int32_t (*zone)(int64_t)) {
  FakeClock c;
  c.setOffsetRule(zone);
  return family::bedtimeAt(&w, 1, c, now);
}

void test_window_past_midnight() {
  const Bedtime w{kFriday, at(21), at(7)};
  const int64_t fri = utc(2026, 1, 2, 0) - 19800;  // Friday 0:00 in Kolkata
  TEST_ASSERT_FALSE(state(w, fri + 21 * kHour - 1, kolkata).active);
  TEST_ASSERT_EQUAL_INT64(fri + 21 * kHour, state(w, fri + 21 * kHour - 1, kolkata).checkAt);
  const BedtimeState s = state(w, fri + 21 * kHour, kolkata);
  TEST_ASSERT_TRUE(s.active);
  TEST_ASSERT_EQUAL_INT64(fri + 31 * kHour, s.until);
  TEST_ASSERT_EQUAL_INT64(fri + 22 * kHour, s.checkAt);
  TEST_ASSERT_TRUE(state(w, fri + 31 * kHour - 1, kolkata).active);
  TEST_ASSERT_FALSE(state(w, fri + 31 * kHour, kolkata).active);
  TEST_ASSERT_FALSE(state(w, fri + 2 * kHour, kolkata).active);  // Friday morning: Thursday's night
}

void test_whole_day_and_overlaps() {
  FakeClock c;
  c.setOffsetRule(kolkata);
  const int64_t fri = utc(2026, 1, 2, 0) - 19800;
  // Friday evening, all of Saturday, and Sunday until noon: one bedtime.
  const Bedtime w[] = {{kSunday, at(0), at(12)}, {kSaturday, at(0), at(0)}, {kFriday, at(20), at(1)}};
  const BedtimeState s = family::bedtimeAt(w, 3, c, fri + 21 * kHour);
  TEST_ASSERT_TRUE(s.active);
  TEST_ASSERT_EQUAL_INT64(fri + 60 * kHour, s.until);
  const Bedtime always{kEveryDay, at(9), at(9)};
  TEST_ASSERT_TRUE(family::bedtimeAt(&always, 1, c, fri).active);
  TEST_ASSERT_EQUAL_INT64(0, family::bedtimeAt(&always, 1, c, fri).until);
  TEST_ASSERT_FALSE(family::bedtimeAt(nullptr, 0, c, fri).active);
  for (const Bedtime bad : {Bedtime{0, 0, 60}, Bedtime{0x80, 0, 60}, Bedtime{1, family::kDayMinutes, 60}})
    TEST_ASSERT_FALSE(bad.valid());
}

void test_nights_with_a_clock_change() {
  // Spring: Saturday 21:00 to Sunday 7:00 is 9 hours long, in autumn 11.
  const Bedtime w{kSaturday, at(21), at(7)};
  TEST_ASSERT_EQUAL_INT64(utc(2026, 3, 29, 5), state(w, utc(2026, 3, 28, 20), berlin).until);
  TEST_ASSERT_EQUAL_INT64(utc(2026, 10, 25, 6), state(w, utc(2026, 10, 24, 19), berlin).until);
  // An end that is skipped, and one that comes twice.
  const Bedtime half{kSaturday, at(21), at(2, 30)};
  TEST_ASSERT_EQUAL_INT64(utc(2026, 3, 29, 1), state(half, utc(2026, 3, 28, 20), berlin).until);
  TEST_ASSERT_EQUAL_INT64(utc(2026, 10, 25, 0, 30), state(half, utc(2026, 10, 24, 19), berlin).until);
  // A window that lies in the skipped hour doesn't happen.
  const Bedtime gone{kSunday, at(2, 10), at(2, 50)};
  for (int m = -90; m < 90; m++) TEST_ASSERT_FALSE(state(gone, utc(2026, 3, 29, 1) + m * 60, berlin).active);
  // The day that starts at 1:00.
  const Bedtime day{kSunday, at(0), at(0)};
  const BedtimeState s = state(day, utc(2026, 3, 28, 22), midnight);
  TEST_ASSERT_TRUE(s.active);
  TEST_ASSERT_EQUAL_INT64(utc(2026, 3, 29, 21), s.until);
  TEST_ASSERT_FALSE(state(day, utc(2026, 3, 28, 22) - 1, midnight).active);
}

// Outside a clock change the plain rule holds: compare weekday and minute with the window.
bool plainly(const Bedtime& w, const util::CivilTime& t) {
  const int m = t.hour * 60 + t.minute, day = util::weekday(t);
  const bool today = w.days & (1 << day), before = w.days & (1 << ((day + 6) % 7));
  if (w.end > w.start) return today && m >= w.start && m < w.end;
  return (today && m >= w.start) || (before && m < w.end);
}

void test_against_every_ten_minutes() {
  struct {
    int32_t (*zone)(int64_t);
    int64_t change;
  } const zones[] = {{berlin, utc(2026, 3, 29, 1)},    {berlin, utc(2026, 10, 25, 1)},
                     {lordHowe, utc(2026, 4, 4, 15)},  {lordHowe, utc(2026, 10, 3, 15, 30)},
                     {midnight, utc(2026, 3, 28, 22)}, {midnight, utc(2026, 10, 24, 21)}};
  const Bedtime windows[] = {{kEveryDay, at(21), at(7)},
                             {kSaturday | kSunday, at(1, 40), at(4)},
                             {0x3E, at(8), at(15, 30)},
                             {kSunday, at(0), at(0)}};
  for (const auto& z : zones)
    for (const Bedtime& w : windows) {
      FakeClock c;
      c.setOffsetRule(z.zone);
      BedtimeState last;
      int64_t valid = 0;
      for (int64_t t = z.change - 60 * kHour; t < z.change + 60 * kHour; t += 600) {
        const BedtimeState s = family::bedtimeAt(&w, 1, c, t);
        if (t < z.change - 3 * kHour || t > z.change + 3 * kHour)
          TEST_ASSERT_EQUAL(plainly(w, c.localTimeAt(t)), s.active);
        TEST_ASSERT_TRUE(s.checkAt > t && s.checkAt <= t + kHour);
        // What was said holds until `checkAt`, and the end is where it was announced.
        if (t < valid) {
          TEST_ASSERT_EQUAL(last.active, s.active);
          if (s.active) TEST_ASSERT_EQUAL_INT64(last.until, s.until);
        }
        last = s;
        valid = s.checkAt;
      }
    }
}

}  // namespace

void runScheduleTests() {
  RUN_TEST(test_window_past_midnight);
  RUN_TEST(test_whole_day_and_overlaps);
  RUN_TEST(test_nights_with_a_clock_change);
  RUN_TEST(test_against_every_ten_minutes);
}
