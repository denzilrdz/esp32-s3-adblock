// Bedtimes against a check by the minute, in zones with awkward clock changes.

#include <unity.h>

#include <initializer_list>
#include <random>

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

// Every window of ten days, joined until nothing changes: slow and simple.
BedtimeState simply(const Bedtime* w, size_t count, const FakeClock& c, int64_t now) {
  BedtimeState s;
  int64_t end = now;
  s.checkAt = now + kHour;
  for (bool longer = true; longer;) {
    longer = false;
    for (int d = -2; d <= 8; d++)
      for (size_t i = 0; i < count; i++) {
        const util::CivilTime day = util::addDays(c.localTimeAt(now), d);
        if (!(w[i].days & (1 << util::weekday(day)))) continue;
        const int64_t from = family::momentOf(day, w[i].start, c);
        const int64_t to = family::momentOf(w[i].end > w[i].start ? day : util::addDays(day, 1), w[i].end, c);
        if (from > now && to > from && from < s.checkAt) s.checkAt = from;
        if (from > end || to <= end) continue;
        end = to;
        longer = true;
      }
  }
  s.active = end > now;
  s.until = end - now > 7 * 24 * kHour || !s.active ? 0 : end;
  if (s.active) s.checkAt = end < now + kHour ? end : now + kHour;
  return s;
}

void test_random_weeks_against_the_simple_way() {
  std::mt19937 rng(20261231);
  int32_t (*const zones[])(int64_t) = {berlin, lordHowe, midnight, kolkata};
  int active = 0, endless = 0;
  for (int i = 0; i < 3000; i++) {
    FakeClock c;
    c.setOffsetRule(zones[i % 4]);
    Bedtime w[family::kMaxWindows];
    const size_t n = 1 + rng() % family::kMaxWindows;
    for (size_t k = 0; k < n; k++) {
      w[k].days = static_cast<uint8_t>(1 + rng() % 0x7F);
      w[k].start = static_cast<uint16_t>(rng() % 48 * 30);
      w[k].end = static_cast<uint16_t>(rng() % 48 * 30);
    }
    const int64_t changes[] = {utc(2026, 3, 28, 22), utc(2026, 4, 4, 15), utc(2026, 10, 25, 1)};
    const int64_t now = changes[rng() % 3] + (static_cast<int64_t>(rng() % 961) - 480) * 1800;
    const BedtimeState want = simply(w, n, c, now), got = family::bedtimeAt(w, n, c, now);
    TEST_ASSERT_EQUAL(want.active, got.active);
    TEST_ASSERT_EQUAL_INT64(want.until, got.until);
    TEST_ASSERT_EQUAL_INT64(want.checkAt, got.checkAt);
    active += want.active;
    endless += want.active && !want.until;
  }
  TEST_ASSERT_GREATER_THAN(300, active);
  TEST_ASSERT_GREATER_THAN(30, endless);
}

void test_the_end_is_known_up_to_seven_days_ahead() {
  FakeClock c;
  c.setOffsetRule(kolkata);
  const int64_t sunday = utc(2026, 1, 4, 0) - 19800;
  // From Sunday 9:30 on, and then on and on until the next Sunday, 9:20.
  const Bedtime w[] = {
      {0x3F, at(9, 30), at(9, 30)}, {kSaturday, at(9, 30), at(0, 5)}, {kSunday, at(0, 5), at(9, 20)}};
  const BedtimeState s = family::bedtimeAt(w, 3, c, sunday + 9 * kHour + 1800);
  TEST_ASSERT_EQUAL_INT64(sunday + 7 * 24 * kHour + 9 * kHour + 1200, s.until);
}

// The week ahead can be an hour short: that is no end of a bedtime that has none.
void test_an_endless_bedtime_has_no_end_before_a_clock_change() {
  FakeClock c;
  c.setOffsetRule(berlin);
  const Bedtime w{kEveryDay, at(0), at(0)};
  for (int64_t t = utc(2026, 3, 15, 0); t < utc(2026, 4, 5, 0); t += 600) {
    const BedtimeState s = family::bedtimeAt(&w, 1, c, t);
    TEST_ASSERT_TRUE(s.active);
    TEST_ASSERT_EQUAL_INT64(0, s.until);
  }
}

void test_what_an_answer_costs_at_the_most() {
  struct Counting final : hal::IClock {
    uint64_t monotonicMs() const override { return 0; }
    bool wallClockSynced() const override { return true; }
    int64_t unixTime() const override { return 0; }
    util::CivilTime localTimeAt(int64_t t) const override {
      calls++;
      return util::civilFromUnix(t, berlin(t));
    }
    mutable int calls = 0;
  } c;
  Bedtime w[family::kMaxWindows];  // each leads into the one before it
  for (int i = 0; i < 8; i++) w[7 - i] = {kEveryDay, at(i * 3), static_cast<uint16_t>((i + 1) % 8 * 180)};
  TEST_ASSERT_TRUE(family::bedtimeAt(w, 8, c, utc(2026, 3, 27, 12)).active);
  TEST_ASSERT_LESS_THAN(800, c.calls);
}

}  // namespace

void runScheduleTests() {
  RUN_TEST(test_window_past_midnight);
  RUN_TEST(test_whole_day_and_overlaps);
  RUN_TEST(test_nights_with_a_clock_change);
  RUN_TEST(test_against_every_ten_minutes);
  RUN_TEST(test_random_weeks_against_the_simple_way);
  RUN_TEST(test_the_end_is_known_up_to_seven_days_ahead);
  RUN_TEST(test_an_endless_bedtime_has_no_end_before_a_clock_change);
  RUN_TEST(test_what_an_answer_costs_at_the_most);
}
