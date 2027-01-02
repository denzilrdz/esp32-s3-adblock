// Tests for the counters behind the charts (lib/core/diag/top_names, history, history_file,
// history_api): hours against every clock there is, today's lists, privacy levels, the file and
// the JSON answer of GET /api/history.

#include <unity.h>

#include <atomic>
#include <cstring>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <random>
#include <string>
#include <thread>
#include <vector>

#include "diag/history.h"
#include "diag/history_api.h"
#include "diag/history_file.h"
#include "fakes/fake_clock.h"
#include "fakes/mem_file_system.h"
#include "top_names_tests.h"
#include "util/bytes.h"
#include "util/crc32.h"
#include "util/json.h"

using diag::History;
using diag::HistoryFile;
using diag::HistorySnapshot;
using diag::QueryLogLevel;
using diag::QueryOutcome;

static FakeClock fakeClock;

void setUp() {
  fakeClock = FakeClock{};
}
void tearDown() {}

namespace {

constexpr uint32_t kHour = 3600;

class StdLock final : public hal::ILock {
 public:
  void lock() override { m_.lock(); }
  void unlock() override { m_.unlock(); }

 private:
  std::mutex m_;
};

// Another task that gets the lock right after an unlock(): `then` runs there, outside the lock.
class HookLock final : public hal::ILock {
 public:
  void lock() override {
    TEST_ASSERT_FALSE(held_);
    held_ = true;
  }
  void unlock() override {
    held_ = false;
    if (!then || busy_) return;
    busy_ = true;
    then(++unlocks);
    busy_ = false;
  }
  std::function<void(int)> then;
  int unlocks = 0;

 private:
  bool held_ = false, busy_ = false;
};

uint32_t ip(uint8_t a, uint8_t b, uint8_t c, uint8_t d) {
  const uint8_t bytes[4] = {a, b, c, d};
  uint32_t v;
  memcpy(&v, bytes, 4);
  return v;
}
const uint32_t kPhone = ip(192, 168, 1, 20);
const uint32_t kTv = ip(192, 168, 1, 31);

// One run of the device: memory full of what an earlier run left.
struct Board {
  explicit Board(QueryLogLevel level = QueryLogLevel::kFull)
      : mem((History::bytes() + 7) / 8, 0xEEEEEEEEEEEEEEEEull), h(mem.data(), lock, fakeClock, level, 99) {}

  void ask(uint32_t count = 1, QueryOutcome o = QueryOutcome::kForwarded, uint32_t us = 20000,
           const std::string& name = "example.com", uint32_t client = kPhone) {
    for (uint32_t i = 0; i < count; i++) h.record(client, name.data(), name.size(), o, us);
  }
  void block(const std::string& name, uint32_t client = kPhone, uint32_t count = 1) {
    ask(count, QueryOutcome::kBlocked, 150, name, client);
  }
  const HistorySnapshot& shot() {
    TEST_ASSERT_TRUE(h.snapshot(*s));
    return *s;
  }
  // start -> lookups, checked to be in order and without doubles.
  std::map<uint32_t, uint32_t> hours() {
    const HistorySnapshot& x = shot();
    std::map<uint32_t, uint32_t> m;
    for (size_t i = 0; i < x.hours; i++) {
      if (i) TEST_ASSERT_TRUE(x.hour[i].start > x.hour[i - 1].start);
      m[x.hour[i].start] = x.hour[i].t.n;
    }
    return m;
  }
  uint32_t lastHour() {
    const HistorySnapshot& x = shot();
    TEST_ASSERT_GREATER_THAN(0, x.hours);
    return x.hour[x.hours - 1].start;
  }
  std::string memory() const {
    return std::string(reinterpret_cast<const char*>(mem.data()), mem.size() * 8);
  }

  StdLock lock;
  std::vector<uint64_t> mem;
  History h;
  std::unique_ptr<HistorySnapshot> s{new HistorySnapshot};
};

uint32_t local(int y, int mo, int d, int h, int mi = 0, int s = 0, int32_t offset = 19800) {
  util::CivilTime t;
  t.year = y;
  t.month = mo;
  t.day = d;
  t.hour = h;
  t.minute = mi;
  t.second = s;
  return static_cast<uint32_t>(util::unixFromCivil(t, offset));
}

void setClock(uint32_t at) {
  fakeClock.setUnix(at);
  fakeClock.setSynced(true);
}

// Time passes as on the board: a tick every 2 s, or every `step` seconds.
void run(Board& b, uint32_t seconds, uint32_t step = 2) {
  for (uint32_t t = 0; t < seconds; t += step) {
    fakeClock.advanceSeconds(step);
    b.h.tick();
  }
}

// ---- hours ----

void test_outcomes_and_answer_times() {
  Board b;
  setClock(local(2026, 12, 31, 10, 20));
  b.h.tick();
  b.ask(3, QueryOutcome::kForwarded, 20000);
  b.ask(4, QueryOutcome::kCached, 120);
  b.ask(5, QueryOutcome::kBlocked, 90);
  for (const QueryOutcome o :
       {QueryOutcome::kBanned, QueryOutcome::kLocal, QueryOutcome::kRewritten, QueryOutcome::kFailed})
    b.ask(1, o, 7000);
  b.h.record(ip(127, 0, 0, 1), "own.example", 11, QueryOutcome::kForwarded, 5);  // the board's own
  // An old answer after 2.5 s of failed tries counts, but not its time.
  b.h.record(ip(192, 168, 1, 9), "old.example", 11, QueryOutcome::kCached, 2500000,
             diag::QueryReason::kStale);
  const HistorySnapshot& s = b.shot();
  TEST_ASSERT_EQUAL_UINT(1, s.hours);
  TEST_ASSERT_EQUAL_UINT32(local(2026, 12, 31, 10), s.hour[0].start);  // UTC+05:30: not a UTC hour
  const diag::HourTotals& t = s.hour[0].t;
  TEST_ASSERT_EQUAL_UINT32(17, t.n);
  TEST_ASSERT_EQUAL_UINT32(5, t.b);
  TEST_ASSERT_EQUAL_UINT32(5, t.m);
  TEST_ASSERT_EQUAL_UINT32(3, t.f);
  TEST_ASSERT_TRUE(t.bUs == 450 && t.mUs == 480 && t.fUs == 60000);
}

// The maintenance task can be busy for minutes: the hour changes on time all the same.
void test_hour_changes_on_time_without_a_tick() {
  Board b;
  const uint32_t ten = local(2026, 12, 31, 10);
  setClock(ten + 3590);
  b.h.tick();
  fakeClock.advanceSeconds(9);
  b.ask(2);
  fakeClock.advanceSeconds(1);
  b.ask(3);
  fakeClock.advanceSeconds(300);
  b.h.tick();
  b.ask(4);
  const auto h = b.hours();
  TEST_ASSERT_EQUAL_UINT(2, h.size());
  TEST_ASSERT_EQUAL_UINT32(2, h.at(ten));
  TEST_ASSERT_EQUAL_UINT32(7, h.at(ten + kHour));
  // Even for hours.
  fakeClock.advanceSeconds(3 * kHour);
  b.ask(5);
  TEST_ASSERT_EQUAL_UINT32(5, b.hours().at(ten + 4 * kHour));
}

void test_an_hour_without_lookups_is_there() {
  Board b;
  const uint32_t ten = local(2026, 12, 31, 10);
  setClock(ten);
  b.h.tick();
  run(b, 2 * kHour + 10);
  const auto h = b.hours();
  TEST_ASSERT_EQUAL_UINT(3, h.size());
  TEST_ASSERT_EQUAL_UINT32(0, h.at(ten + kHour));
}

void test_a_week_and_more_keeps_the_last_192_hours() {
  Board b;
  const uint32_t start = local(2026, 12, 20, 7, 13);
  setClock(start);
  b.h.tick();
  uint32_t hoursRun = 0;
  for (; hoursRun < 24 * 21; hoursRun++) {
    b.ask(hoursRun + 1);
    run(b, kHour, 60);
    const auto h = b.hours();
    TEST_ASSERT_EQUAL_UINT(std::min<size_t>(hoursRun + 2, History::kHours), h.size());
  }
  const auto h = b.hours();
  const uint32_t first = local(2026, 12, 20, 7);
  TEST_ASSERT_EQUAL_UINT32(first + hoursRun * kHour, h.rbegin()->first);
  TEST_ASSERT_EQUAL_UINT32(h.rbegin()->first - 191 * kHour, h.begin()->first);
  for (const auto& e : h)
    if (e.first != h.rbegin()->first) TEST_ASSERT_EQUAL_UINT32((e.first - first) / kHour + 1, e.second);
}

void test_today_is_since_local_midnight() {
  Board b;
  diag::HourTotals t;
  b.ask(9);
  TEST_ASSERT_FALSE(b.h.today(t));  // no clock: nobody knows what day it is
  setClock(local(2026, 12, 30, 22, 30));
  b.h.tick();
  b.ask(5);
  TEST_ASSERT_TRUE(b.h.today(t));
  TEST_ASSERT_EQUAL_UINT32(14, t.n);
  run(b, 2 * kHour, 10);  // 00:30
  b.ask(3, QueryOutcome::kBlocked, 90);
  b.ask(4, QueryOutcome::kCached, 120);
  run(b, kHour, 10);
  b.ask(2, QueryOutcome::kForwarded, 20000);
  TEST_ASSERT_TRUE(b.h.today(t));
  TEST_ASSERT_EQUAL_UINT32(9, t.n);
  TEST_ASSERT_EQUAL_UINT32(3, t.b);
  TEST_ASSERT_EQUAL_UINT32(4, t.m);
  TEST_ASSERT_EQUAL_UINT32(2, t.f);
  TEST_ASSERT_TRUE(t.bUs == 270 && t.mUs == 480 && t.fUs == 40000);
  // The same hours that GET /api/history has.
  uint32_t n = 0;
  for (const auto& e : b.hours())
    if (e.first >= local(2026, 12, 31, 0)) n += e.second;
  TEST_ASSERT_EQUAL_UINT32(t.n, n);
}

void test_no_clock_then_set() {
  Board b;
  b.ask(5);
  run(b, 40);
  TEST_ASSERT_EQUAL_UINT(0, b.shot().hours);
  TEST_ASSERT_EQUAL_UINT32(0, b.shot().now);
  TEST_ASSERT_EQUAL_UINT32(0, b.shot().since);
  TEST_ASSERT_EQUAL_UINT(1, b.shot().devices);  // the lists work without a clock
  setClock(local(2026, 12, 31, 10, 30));
  b.h.tick();
  b.ask(2);
  const auto h = b.hours();
  TEST_ASSERT_EQUAL_UINT(1, h.size());
  TEST_ASSERT_EQUAL_UINT32(7, h.at(local(2026, 12, 31, 10)));
  TEST_ASSERT_UINT32_WITHIN(2, local(2026, 12, 31, 10, 29, 20), b.shot().since);  // the start
}

// Hours of an evening without internet are not lost, and no lookup is counted twice.
void test_hours_without_a_clock_are_placed_later() {
  Board b;
  b.ask(100);
  run(b, 3 * kHour + 600, 20);  // up 3 h 10 min
  b.ask(7);
  // So the start was at 10:50, and most of that first hour belongs to 11:00. Its last ten
  // minutes share 13:00 with the hour from 12:50.
  setClock(local(2026, 12, 31, 14));
  b.h.tick();
  const auto h = b.hours();
  TEST_ASSERT_EQUAL_UINT(4, h.size());
  TEST_ASSERT_EQUAL_UINT32(100, h.at(local(2026, 12, 31, 11)));
  TEST_ASSERT_EQUAL_UINT32(0, h.at(local(2026, 12, 31, 12)));
  TEST_ASSERT_EQUAL_UINT32(7, h.at(local(2026, 12, 31, 13)));
  TEST_ASSERT_EQUAL_UINT32(0, h.at(local(2026, 12, 31, 14)));
  b.h.tick();
  TEST_ASSERT_TRUE(h == b.hours());
}

void test_two_weeks_without_a_clock_stay_bounded() {
  Board b;
  for (int i = 0; i < 14 * 24; i++) {
    b.ask(1);
    run(b, kHour, 600);
  }
  setClock(local(2026, 12, 31, 14, 15));
  b.h.tick();
  const auto h = b.hours();
  TEST_ASSERT_EQUAL_UINT(History::kHours, h.size());
  uint32_t sum = 0;
  for (const auto& e : h) sum += e.second;
  TEST_ASSERT_UINT32_WITHIN(2, History::kHours, sum);
}

void test_small_steps_at_a_full_hour() {
  Board b;
  const uint32_t eleven = local(2026, 12, 31, 11);
  setClock(eleven - 1);
  b.h.tick();
  b.ask(10);
  fakeClock.advanceSeconds(2);
  b.h.tick();
  b.ask(1);
  fakeClock.setUnix(eleven - 2);                   // NTP: it was a little fast
  TEST_ASSERT_EQUAL_UINT32(eleven, b.lastHour());  // until the next tick
  b.h.tick();
  b.ask(10);
  fakeClock.advanceSeconds(3);
  b.h.tick();
  b.ask(1);
  const auto h = b.hours();
  TEST_ASSERT_EQUAL_UINT(2, h.size());
  TEST_ASSERT_EQUAL_UINT32(20, h.at(eleven - kHour));
  TEST_ASSERT_EQUAL_UINT32(2, h.at(eleven));
}

// A wrong clock for a while, ahead or behind, costs no hour counted before it.
void test_wrong_clock_does_not_lose_hours() {
  for (const int64_t error : {int64_t{400} * 86400, int64_t{-400} * 86400, int64_t{30} * 86400}) {
    setUp();
    Board b;
    const uint32_t start = local(2026, 12, 20, 0, 5);
    setClock(start);
    b.h.tick();
    for (int i = 0; i < 100; i++) {
      b.ask(3);
      run(b, kHour, 60);
    }
    const auto before = b.hours();
    fakeClock.setUnix(fakeClock.unixTime() + error);
    b.h.tick();
    b.ask(5);
    TEST_ASSERT_EQUAL_UINT32(5, b.hours().rbegin()->second);
    run(b, 2 * kHour, 60);
    fakeClock.setUnix(fakeClock.unixTime() - error);
    b.h.tick();
    b.ask(9);
    auto after = b.hours();
    TEST_ASSERT_EQUAL_UINT32(9, after.rbegin()->second);
    TEST_ASSERT_EQUAL_UINT32(before.rbegin()->first + 2 * kHour, after.rbegin()->first);
    after.erase(std::prev(after.end()));
    TEST_ASSERT_TRUE(before == after);
  }
}

// What was counted while the clock was a day ahead is not there when that day comes, also not
// after a restart in between.
void test_hours_of_a_clock_that_was_ahead_do_not_come_back() {
  for (const bool restart : {false, true}) {
    setUp();
    const uint32_t ten = local(2026, 12, 20, 10);
    std::unique_ptr<Board> b(new Board);
    setClock(ten);
    b->h.tick();
    b->ask(7);
    fakeClock.setUnix(ten + 86400 + 60);
    b->h.tick();
    b->ask(500);
    fakeClock.setUnix(ten + 120);
    b->h.tick();
    b->ask(1);
    if (restart) {
      std::vector<uint8_t> file(History::kFileBytes);
      const size_t len = b->h.save(file.data());
      b.reset(new Board);
      TEST_ASSERT_TRUE(b->h.restore(file.data(), len));
      b->h.tick();
    }
    run(*b, 86400, 60);
    b->ask(3);
    const auto h = b->hours();
    TEST_ASSERT_EQUAL_UINT32(8, h.at(ten));
    TEST_ASSERT_EQUAL_UINT32(3, h.at(ten + 86400));
    TEST_ASSERT_EQUAL_UINT(25, h.size());
  }
}

// The same when the tick sees the new hour before record() does (the clock was put forward by
// a second), and with a clock that was wrong from the start.
void test_ahead_hours_with_a_drifting_clock() {
  Board b;
  const uint32_t ten = local(2026, 12, 20, 10);
  setClock(ten + 3 * kHour);
  b.h.tick();
  b.ask(500);
  fakeClock.setUnix(ten);
  b.h.tick();
  run(b, 3 * kHour - 2);
  fakeClock.setUnix(ten + 3 * kHour);
  b.h.tick();
  b.ask(3);
  TEST_ASSERT_EQUAL_UINT32(3, b.hours().at(ten + 3 * kHour));
}

// Put back to the right time, the hour that was running before goes on.
void test_a_clock_behind_for_a_while_keeps_the_running_hour() {
  Board b;
  const uint32_t ten = local(2026, 12, 20, 10);
  setClock(ten + 600);
  b.h.tick();
  b.ask(40);
  fakeClock.setUnix(ten - 30 * 86400);
  b.h.tick();
  run(b, 600);
  fakeClock.setUnix(ten + 1200);
  b.h.tick();
  b.ask(2);
  TEST_ASSERT_EQUAL_UINT32(42, b.hours().at(ten));
}

// Central Europe 2026: 29 March 01:00 UTC forward, 25 October 01:00 UTC back.
int32_t berlin(int64_t t) {
  return t >= 1774746000 && t < 1792890000 ? 7200 : 3600;
}
// Lord Howe Island, 5 April 2026: half an hour back, 02:00 -> 01:30 (15:00 UTC the day before).
int32_t lordHowe(int64_t t) {
  return t < 1775314800 ? 39600 : 37800;
}
// Cairo, 24 April 2026: 00:00 -> 01:00.
int32_t cairo(int64_t t) {
  return t < 1776981600 ? 7200 : 10800;
}
// A day whose last hour comes twice: 24:00 -> 23:00.
int32_t lastHourTwice(int64_t t) {
  return t < 1776981600 ? 7200 : 3600;
}

// Azores, 25 October 2026, 01:00 UTC: 01:00 -> 00:00, so the day has two midnights.
int32_t azores(int64_t t) {
  return t < 1792890000 ? 0 : -3600;
}

struct Day {
  size_t hours = 0;
  std::map<uint32_t, uint32_t> sinces;  // since -> hours it was shown
};

// Runs from `from` for `hours` with a lookup in each, and says how each hour of it looked.
Day runDays(int32_t (*rule)(int64_t), uint32_t from, uint32_t hours) {
  Board b;
  fakeClock.setOffsetRule(rule);
  setClock(from);
  b.h.tick();
  Day d;
  for (uint32_t i = 0; i < hours; i++) {
    run(b, 1800, 10);
    b.ask(1);
    d.sinces[b.shot().since]++;
    run(b, 1800, 10);
  }
  d.hours = b.hours().size();
  return d;
}

void test_days_of_23_and_25_hours() {
  const uint32_t mar29 = 1774738800, oct25 = 1792879200;  // local midnights in Berlin
  const Day spring = runDays(berlin, mar29, 23);
  TEST_ASSERT_EQUAL_UINT(24, spring.hours);  // 23 and the first of the next day
  TEST_ASSERT_EQUAL_UINT(1, spring.sinces.size());
  TEST_ASSERT_EQUAL_UINT32(23, spring.sinces.at(mar29));
  setUp();
  const Day autumn = runDays(berlin, oct25, 26);
  TEST_ASSERT_EQUAL_UINT(27, autumn.hours);
  TEST_ASSERT_EQUAL_UINT32(25, autumn.sinces.at(oct25));
  TEST_ASSERT_EQUAL_UINT32(1, autumn.sinces.at(oct25 + 25 * kHour));
}

void test_clock_changes_at_midnight() {
  const uint32_t change = 1776981600;
  // 00:00 becomes 01:00: the day starts there and has 23 hours.
  const Day a = runDays(cairo, change - 2 * kHour, 26);
  TEST_ASSERT_EQUAL_UINT32(23, a.sinces.at(change));
  TEST_ASSERT_EQUAL_UINT32(1, a.sinces.at(change + 23 * kHour));
  // 24:00 becomes 23:00: the day goes on for an hour, nothing is forgotten early.
  setUp();
  const Day c = runDays(lastHourTwice, change - 2 * kHour, 4);
  TEST_ASSERT_EQUAL_UINT32(3, c.sinces.at(change - 2 * kHour));
  TEST_ASSERT_EQUAL_UINT32(1, c.sinces.at(change + kHour));
}

// The first of two midnights counts, and nothing is forgotten at the second.
void test_midnight_that_comes_twice() {
  const uint32_t midnight = 1792886400;
  const Day d = runDays(azores, midnight - kHour, 27);
  TEST_ASSERT_EQUAL_UINT32(25, d.sinces.at(midnight));
  TEST_ASSERT_EQUAL_UINT32(1, d.sinces.at(midnight + 25 * kHour));
  TEST_ASSERT_EQUAL_UINT(3, d.sinces.size());  // and the hour of the day before
}

void test_half_hour_clock_change() {
  Board b;
  fakeClock.setOffsetRule(lordHowe);
  const uint32_t change = 1775314800;
  setClock(change - kHour);  // 01:00
  b.h.tick();
  for (int i = 0; i < 6; i++) {
    b.ask(1);
    run(b, 1800, 10);
  }
  const auto h = b.hours();  // 01:00, 01:00 again (from 01:30), 02:00, 03:00
  uint32_t sum = 0;
  for (const auto& e : h) sum += e.second;
  TEST_ASSERT_EQUAL_UINT32(6, sum);
  TEST_ASSERT_EQUAL_UINT32(change + 1800 + kHour, b.lastHour());  // 03:00 of the new time
}

void test_time_zone_changed_in_the_settings() {
  for (const int32_t zone : {0, 5 * 3600 + 45 * 60, -9 * 3600 - 1800, 13 * 3600}) {
    setUp();
    Board b;
    fakeClock.setUtcOffset(0);
    setClock(1798711800);  // 31 December 2026, 10:10 UTC
    b.h.tick();
    b.ask(4);
    fakeClock.setUtcOffset(zone);
    b.h.tick();
    for (int i = 0; i < 40; i++) {
      const uint32_t before = b.hours().rbegin()->second;
      b.ask(1);
      TEST_ASSERT_EQUAL_UINT32(before + 1, b.hours().rbegin()->second);  // the last one runs
      TEST_ASSERT_TRUE(b.lastHour() <= fakeClock.unixTime());
      TEST_ASSERT_TRUE(b.lastHour() + kHour > fakeClock.unixTime());
      run(b, 900, 10);
    }
    const auto h = b.hours();
    uint32_t sum = 0;
    for (const auto& e : h) sum += e.second;
    TEST_ASSERT_EQUAL_UINT32(44, sum);
    const uint32_t last = h.rbegin()->first;
    TEST_ASSERT_EQUAL_UINT32(0, (last + zone) % kHour);  // a full hour in the new zone
  }
}

// ---- finished days ----

using diag::DayTotals;

std::vector<DayTotals> finished(Board& b) {
  const HistorySnapshot& s = b.shot();
  for (size_t i = 1; i < s.days; i++) TEST_ASSERT_TRUE(s.day[i].date > s.day[i - 1].date);
  return {s.day, s.day + s.days};
}

uint16_t date(int y, int mo, int d) {
  return static_cast<uint16_t>(local(y, mo, d, 0, 0, 0, 0) / 86400);
}

void expectDay(const DayTotals& d, uint16_t day, uint32_t n, int hours, int of) {
  TEST_ASSERT_EQUAL_UINT(day, d.date);
  TEST_ASSERT_EQUAL_UINT32(n, d.n);
  TEST_ASSERT_EQUAL_INT(hours, d.hours);
  TEST_ASSERT_EQUAL_INT(of, d.of);
}

// `perHour` lookups in each of `hours` hours, the clock at a full hour.
void live(Board& b, uint32_t hours, uint32_t perHour) {
  for (uint32_t i = 0; i < hours; i++) {
    b.ask(perHour);
    run(b, kHour, 60);
  }
}

void test_days_are_added_up_when_they_end() {
  Board b;
  setClock(local(2026, 12, 20, 10));
  b.h.tick();
  b.block("a.example", kPhone, 5);
  live(b, 13, 2);
  TEST_ASSERT_EQUAL_UINT(0, finished(b).size());  // 23:00: the day isn't over
  live(b, 1, 2);
  auto d = finished(b);
  TEST_ASSERT_EQUAL_UINT(1, d.size());
  expectDay(d[0], date(2026, 12, 20), 33, 14, 24);  // only known from 10:00 on
  TEST_ASSERT_EQUAL_UINT32(5, d[0].b);
  live(b, 24, 0);
  d = finished(b);
  TEST_ASSERT_EQUAL_UINT(2, d.size());
  expectDay(d[1], date(2026, 12, 21), 0, 24, 24);  // quiet, and known to be
}

void test_the_last_30_finished_days_are_shown() {
  Board b;
  setClock(local(2026, 11, 1, 0));
  b.h.tick();
  for (uint32_t day = 0; day < 75; day++) {  // longer than there are places
    live(b, 24, day + 1);
    const auto d = finished(b);
    TEST_ASSERT_EQUAL_UINT(std::min<size_t>(day + 1, History::kDays), d.size());
    for (const DayTotals& x : d) {
      const uint32_t which = x.date - date(2026, 11, 1);
      expectDay(x, x.date, 24 * (which + 1), 24, 24);
    }
    TEST_ASSERT_EQUAL_UINT(date(2026, 11, 1) + day, d.back().date);
  }
}

void test_finished_days_of_23_and_25_hours() {
  struct Case {
    int32_t (*rule)(int64_t);
    uint32_t from, hours;
  };
  for (const Case& c :
       {Case{berlin, 1774738800, 23}, Case{berlin, 1792879200, 25}, Case{cairo, 1776981600, 23},
        Case{lastHourTwice, 1776981600 - 24 * kHour, 25}, Case{azores, 1792886400, 25}}) {
    setUp();
    Board b;
    fakeClock.setOffsetRule(c.rule);
    setClock(c.from - 2 * kHour);
    b.h.tick();
    live(b, 2 + c.hours + 24, 1);
    const auto d = finished(b);
    TEST_ASSERT_EQUAL_UINT(3, d.size());
    TEST_ASSERT_EQUAL_UINT32(2, d[0].n);
    TEST_ASSERT_EQUAL_UINT32(c.from, d[1].start);
    expectDay(d[1], d[0].date + 1, c.hours, static_cast<int>(c.hours), static_cast<int>(c.hours));
    expectDay(d[2], d[0].date + 2, 24, 24, 24);
  }
  // Half an hour back: 24.5 hours, and hours that overlap. Nothing is missing.
  setUp();
  Board b;
  fakeClock.setOffsetRule(lordHowe);
  setClock(1775314800 - 2 * kHour);  // midnight
  b.h.tick();
  for (int i = 0; i < 49; i++) {
    b.ask(1);
    run(b, 1800, 10);
  }
  const auto d = finished(b);
  TEST_ASSERT_EQUAL_UINT(1, d.size());
  expectDay(d[0], d[0].date, 49, 24, 24);
}

// Each lookup stays in one day, for as far back as the hours go.
void test_days_follow_a_new_time_zone() {
  for (const int32_t zone : {5 * 3600 + 45 * 60, -9 * 3600 - 1800, 13 * 3600}) {
    setUp();
    Board b;
    fakeClock.setUtcOffset(0);
    setClock(local(2026, 12, 20, 23, 0, 0, 0));
    b.h.tick();
    live(b, 4 * 24, 1);
    const int64_t now = fakeClock.unixTime();
    const auto before = finished(b);
    TEST_ASSERT_EQUAL_UINT(4, before.size());
    fakeClock.setUtcOffset(zone);
    b.h.tick();
    std::map<uint16_t, uint32_t> want;
    for (const auto& e : b.hours())
      if (e.second) want[static_cast<uint16_t>((e.first + zone) / 86400)] += e.second;
    want.erase(static_cast<uint16_t>((now + zone) / 86400));
    const auto d = finished(b);
    TEST_ASSERT_EQUAL_UINT(want.size(), d.size());
    for (const DayTotals& x : d) TEST_ASSERT_EQUAL_UINT32(want.at(x.date), x.n);
    // And back.
    fakeClock.setUtcOffset(0);
    b.h.tick();
    const auto after = finished(b);
    TEST_ASSERT_EQUAL_UINT(before.size(), after.size());
    for (size_t i = 0; i < after.size(); i++)
      expectDay(after[i], before[i].date, before[i].n, before[i].hours, before[i].of);
  }
}

// Older days can't be counted again: they keep their numbers.
void test_old_days_stay_in_a_new_time_zone() {
  Board b;
  fakeClock.setUtcOffset(0);
  setClock(local(2026, 12, 1, 0, 0, 0, 0));
  b.h.tick();
  live(b, 20 * 24, 1);
  fakeClock.setUtcOffset(13 * 3600);
  b.h.tick();
  const auto d = finished(b);
  TEST_ASSERT_EQUAL_UINT(20, d.size());
  for (const DayTotals& x : d) TEST_ASSERT_EQUAL_UINT32(24, x.n);
}

void test_a_wrong_clock_does_not_lose_days() {
  for (const int64_t error : {int64_t{400} * 86400, int64_t{-400} * 86400, int64_t{15} * 86400}) {
    setUp();
    Board b;
    setClock(local(2026, 10, 1, 0));
    b.h.tick();
    live(b, 50 * 24, 1);
    const auto before = finished(b);
    TEST_ASSERT_EQUAL_UINT(History::kDays, before.size());
    fakeClock.setUnix(fakeClock.unixTime() + error);
    b.h.tick();
    live(b, 3 * 24, 7);
    fakeClock.setUnix(fakeClock.unixTime() - error - 3 * 86400);
    b.h.tick();
    const auto after = finished(b);
    TEST_ASSERT_EQUAL_UINT(before.size(), after.size());
    for (size_t i = 0; i < after.size(); i++) expectDay(after[i], before[i].date, 24, 24, 24);
    // The days it made up are not there when they come.
    for (int i = 0; i < 25; i++) live(b, 24, 2);
    for (const DayTotals& x : finished(b))
      TEST_ASSERT_EQUAL_UINT32(x.date > before.back().date ? 48 : 24, x.n);
  }
}

// Ahead by a few hours, over midnight and back: the day is not over, and is counted to its end.
void test_a_day_that_ended_too_early() {
  Board b;
  setClock(local(2026, 12, 20, 0));
  b.h.tick();
  live(b, 20, 1);
  fakeClock.setUnix(fakeClock.unixTime() + 6 * kHour);
  b.h.tick();
  expectDay(finished(b).at(0), date(2026, 12, 20), 20, 21, 24);  // 20:00 had begun
  fakeClock.setUnix(fakeClock.unixTime() - 6 * kHour);
  b.h.tick();
  TEST_ASSERT_EQUAL_UINT(0, finished(b).size());
  live(b, 4, 1);
  expectDay(finished(b).at(0), date(2026, 12, 20), 24, 24, 24);
}

// The clock is put back a few seconds over midnight, so the day ends twice: the second sum has as
// many hours and more lookups.
void test_a_day_that_ends_twice() {
  Board b;
  const uint32_t midnight = local(2026, 12, 21, 0);
  setClock(midnight - 24 * kHour);
  b.h.tick();
  live(b, 24, 1);
  expectDay(finished(b).at(0), date(2026, 12, 20), 24, 24, 24);
  fakeClock.setUnix(midnight - 10);
  b.h.tick();
  b.ask(5);
  run(b, 20);
  expectDay(finished(b).at(0), date(2026, 12, 20), 29, 24, 24);
}

// All places are taken and no day is older than the 30 shown: what a clock that was ahead made goes.
void test_made_up_days_make_room_first() {
  Board b;
  const uint32_t start = local(2026, 10, 1, 0);
  setClock(start);
  b.h.tick();
  live(b, 25 * 24, 1);
  fakeClock.setUnix(start + (25 + 400) * 86400);
  b.h.tick();
  live(b, 15 * 24, 7);
  fakeClock.setUnix(start + 25 * 86400);
  b.h.tick();
  live(b, 5 * 24, 1);
  const auto d = finished(b);
  TEST_ASSERT_EQUAL_UINT(30, d.size());
  for (size_t i = 0; i < 30; i++) expectDay(d[i], static_cast<uint16_t>(date(2026, 10, 1) + i), 24, 24, 24);
}

// A clock that is behind sees real days in the future: the oldest day goes before them.
void test_the_oldest_day_makes_room_before_later_ones() {
  Board b;
  const uint32_t start = local(2026, 10, 1, 0);
  setClock(start);
  b.h.tick();
  live(b, 31 * 24, 1);
  fakeClock.setUnix(start + 33 * 86400);  // off: one day with an hour, one without
  b.h.tick();
  live(b, 9 * 24, 1);  // all 40 places are taken
  const int64_t now = fakeClock.unixTime();
  fakeClock.setUnix(start + 32 * 86400 + 12 * kHour);
  b.h.tick();
  live(b, 3, 1);
  fakeClock.setUnix(start + 33 * 86400 + 10 * kHour);
  b.h.tick();
  fakeClock.setUnix(now);
  b.h.tick();
  const auto d = finished(b);
  TEST_ASSERT_EQUAL_UINT(30, d.size());
  for (const DayTotals& x : d)
    if (x.date != date(2026, 10, 1) + 31 && x.date != date(2026, 10, 1) + 32)
      expectDay(x, x.date, 24, 24, 24);
  TEST_ASSERT_EQUAL_UINT(date(2026, 10, 1) + 12, d[0].date);
}

// A made-up day is gone from flash too once the real one begins, also if tick() sees that before the
// counters do: a clock that was put forward by a second.
void test_a_made_up_day_is_erased_when_it_begins() {
  for (const bool early : {false, true}) {
    setUp();
    Board b;
    const uint32_t noon = local(2026, 12, 20, 12);
    setClock(noon + 24 * kHour);
    b.h.tick();
    live(b, 14, 100);  // the 21st is over, by a clock that is a day ahead
    fakeClock.setUnix(noon);
    b.h.tick();
    run(b, 12 * kHour - 2);
    TEST_ASSERT_EQUAL_UINT(0, finished(b).size());
    const uint32_t before = b.h.dayChanges();
    if (early) {
      fakeClock.setUnix(noon + 12 * kHour);
      b.h.tick();
    } else {
      run(b, 2);
    }
    TEST_ASSERT_EQUAL_UINT32(before + 2, b.h.dayChanges());  // the 20th is new, the 21st gone
  }
}

// The days change while the web task copies them: it starts again.
void test_a_reader_starts_again_when_a_day_ends() {
  HookLock lock;
  std::vector<uint64_t> mem((History::bytes() + 7) / 8);
  History h(mem.data(), lock, fakeClock, QueryLogLevel::kFull, 1);
  setClock(local(2026, 12, 20, 10));
  h.tick();
  Board other;  // a file with one day of another date
  other.h.tick();
  live(other, 14, 1);
  std::vector<uint8_t> file(History::kDayFileBytes);
  const size_t len = other.h.saveDays(file.data());
  std::unique_ptr<HistorySnapshot> s(new HistorySnapshot);
  lock.then = [](int) {};  // counts them
  lock.unlocks = 0;
  TEST_ASSERT_TRUE(h.snapshot(*s));
  const int locks = lock.unlocks;
  TEST_ASSERT_EQUAL_UINT(0, s->days);
  lock.unlocks = 0;
  lock.then = [&](int n) {
    if (n == locks - 1) TEST_ASSERT_TRUE(h.restoreDays(file.data(), len));  // after they were copied
  };
  TEST_ASSERT_TRUE(h.snapshot(*s));
  TEST_ASSERT_EQUAL_UINT(1, s->days);
}

void test_days_without_a_clock_come_later() {
  Board b;
  live(b, 30, 1);
  TEST_ASSERT_EQUAL_UINT(0, finished(b).size());
  setClock(local(2026, 12, 21, 6));
  b.h.tick();
  const auto d = finished(b);
  TEST_ASSERT_EQUAL_UINT(1, d.size());
  expectDay(d[0], date(2026, 12, 20), 24, 24, 24);
}

void test_full_counters_stay_full() {
  // 24 hours of the largest count there is, as a file says it.
  std::vector<uint8_t> f(History::kFileBytes);
  Board a;
  setClock(local(2026, 12, 20, 0));
  a.h.tick();
  live(a, 24, 1);
  const size_t len = a.h.save(f.data());
  for (size_t at = History::kHeaderBytes; at < len; at += History::kHourBytes) memset(&f[at + 4], 0xFF, 34);
  util::writeU32Le(&f[12], util::crc32Update(util::crc32(f.data(), 12), &f[History::kHeaderBytes],
                                             len - History::kHeaderBytes));
  Board b;
  TEST_ASSERT_TRUE(b.h.restore(f.data(), len));
  b.h.tick();
  expectDay(finished(b).at(0), date(2026, 12, 20), UINT32_MAX, 24, 24);
  TEST_ASSERT_EQUAL_UINT32(UINT32_MAX, finished(b)[0].b);
}

// ---- other tasks in between ----

// The lists are cleared while the web task copies them: it starts again, or the answer would
// have names without devices.
void test_a_reader_starts_again_when_the_lists_change() {
  HookLock lock;
  std::vector<uint64_t> mem((History::bytes() + 7) / 8);
  History h(mem.data(), lock, fakeClock, QueryLogLevel::kFull, 1);
  setClock(local(2026, 12, 31, 10));
  h.tick();
  h.record(kPhone, "a.example", 9, QueryOutcome::kBlocked, 1);
  std::unique_ptr<HistorySnapshot> s(new HistorySnapshot);
  lock.then = [&](int n) {
    if (n == 1) h.clearLists();
  };
  TEST_ASSERT_TRUE(h.snapshot(*s));
  TEST_ASSERT_EQUAL_UINT(0, s->devices);
  TEST_ASSERT_EQUAL_UINT(0, s->top);
  // Somebody who clears them all the time does not keep it busy for ever.
  lock.then = [&](int) { h.clearLists(); };
  TEST_ASSERT_TRUE(h.snapshot(*s));
}

// The first clock comes after so long that all places are taken by hours counted by uptime. A
// lookup that begins a new hour takes one of them while they are being placed, at any moment.
void test_a_new_hour_while_early_hours_are_placed() {
  bool more = true;
  for (int at = 1; more; at++) {
    setUp();
    HookLock lock;
    std::vector<uint64_t> mem((History::bytes() + 7) / 8);
    History h(mem.data(), lock, fakeClock, QueryLogLevel::kOff, 1);
    for (size_t i = 0; i < History::kSlots + 20; i++) {
      h.record(kPhone, "a", 1, QueryOutcome::kLocal, 1);
      fakeClock.advanceSeconds(kHour);
    }
    const uint32_t eleven = local(2026, 12, 31, 11);
    setClock(eleven - 1);
    lock.unlocks = 0;
    lock.then = [&](int n) {
      if (n != at) return;
      fakeClock.advanceSeconds(2);
      for (int i = 0; i < 5; i++) h.record(kPhone, "a", 1, QueryOutcome::kLocal, 1);
    };
    h.tick();
    more = lock.unlocks >= at;
    lock.then = nullptr;
    if (!more) {
      TEST_ASSERT_GREATER_THAN(static_cast<int>(History::kSlots), at);
      break;
    }
    std::unique_ptr<HistorySnapshot> s(new HistorySnapshot);
    h.tick();
    TEST_ASSERT_TRUE(h.snapshot(*s));
    TEST_ASSERT_EQUAL_UINT32(eleven, s->hour[s->hours - 1].start);
    TEST_ASSERT_EQUAL_UINT32(5, s->hour[s->hours - 1].t.n);
  }
}

void test_no_overflow_at_1000_a_second_for_8_days() {
  // One entry gets what 8 days at 1,000 a second add up to, with the longest times there are.
  diag::HourTotals t;
  const uint64_t n = 8ull * 86400 * 1000;
  TEST_ASSERT_TRUE(n <= UINT32_MAX);
  TEST_ASSERT_TRUE(n * UINT32_MAX / UINT32_MAX == n);  // us is 32 bits: the sum fits 64
  t.fUs = n * UINT32_MAX;
  TEST_ASSERT_TRUE(t.fUs / UINT32_MAX == n);
  // On flash a sum has 48 bits: an hour at that rate with 78 s per lookup.
  TEST_ASSERT_TRUE(3600ull * 1000 * 78 * 1000000 < (1ull << 48));
}

// ---- today's lists ----

void test_devices_and_names_of_today() {
  Board b;
  setClock(local(2026, 12, 31, 0, 0));
  b.h.tick();
  b.ask(5, QueryOutcome::kCached, 100, "ok.example", kTv);
  b.block("ads.example", kPhone, 4);
  b.block("ads.example", kTv, 2);
  b.block("t.example", kTv, 1);
  b.ask(3, QueryOutcome::kBanned, 100, "banned.example", kPhone);
  const HistorySnapshot& s = b.shot();
  TEST_ASSERT_EQUAL_UINT(2, s.devices);
  TEST_ASSERT_EQUAL_UINT32(kTv, s.device[0].ip);
  TEST_ASSERT_EQUAL_UINT32(8, s.device[0].n);
  TEST_ASSERT_EQUAL_UINT32(3, s.device[0].b);
  TEST_ASSERT_EQUAL_UINT32(7, s.device[1].n);
  TEST_ASSERT_EQUAL_UINT32(4, s.device[1].b);
  TEST_ASSERT_EQUAL_UINT(2, s.top);
  TEST_ASSERT_EQUAL_STRING("ads.example", s.name[0].name);
  TEST_ASSERT_EQUAL_UINT32(6, s.name[0].count);
  TEST_ASSERT_EQUAL_UINT32(kPhone, s.name[0].client);
}

void test_a_bedtime_is_counted_but_its_names_are_not_the_most_blocked() {
  Board b;
  setClock(local(2026, 12, 31, 21, 0));
  b.h.tick();
  b.block("ads.example", kPhone, 2);
  for (int i = 0; i < 50; i++)
    b.h.record(kPhone, "mail.example", 12, QueryOutcome::kBlocked, 1, diag::QueryReason::kClosed);
  b.h.record(kPhone, "game.example", 12, QueryOutcome::kBlocked, 1, diag::QueryReason::kProfile);
  const HistorySnapshot& s = b.shot();
  TEST_ASSERT_EQUAL_UINT32(53, s.device[0].b);
  TEST_ASSERT_EQUAL_UINT32(53, s.hour[s.hours - 1].t.b);
  TEST_ASSERT_EQUAL_UINT(2, s.top);
  TEST_ASSERT_EQUAL_STRING("ads.example", s.name[0].name);
  TEST_ASSERT_EQUAL_STRING("game.example", s.name[1].name);
}

void test_midnight_starts_the_lists_again() {
  Board b;
  const uint32_t midnight = local(2027, 1, 1, 0);
  setClock(midnight - 20);
  b.h.tick();
  b.block("old.example");
  b.block("older.example");
  TEST_ASSERT_EQUAL_UINT32(midnight - 20, b.shot().since);
  fakeClock.advanceSeconds(21);
  b.block("new.example", kTv);  // before any tick
  const HistorySnapshot* s = &b.shot();
  TEST_ASSERT_EQUAL_UINT(1, s->devices);
  TEST_ASSERT_EQUAL_UINT32(kTv, s->device[0].ip);
  TEST_ASSERT_EQUAL_UINT(1, s->top);
  TEST_ASSERT_EQUAL_STRING("new.example", s->name[0].name);
  TEST_ASSERT_EQUAL_UINT32(midnight, s->since);
  b.h.tick();
  s = &b.shot();
  TEST_ASSERT_EQUAL_UINT(1, s->top);
  TEST_ASSERT_EQUAL_UINT32(midnight, s->since);
  TEST_ASSERT_TRUE(b.memory().find("old") == std::string::npos);  // overwritten
  // Midnight comes once, also when the next hour changes without a tick.
  fakeClock.advanceSeconds(20);
  b.h.tick();
  fakeClock.advanceSeconds(23 * kHour);
  b.h.tick();
  fakeClock.advanceSeconds(kHour);
  b.block("a.example");
  fakeClock.advanceSeconds(kHour);
  b.block("b.example");
  TEST_ASSERT_EQUAL_UINT(2, b.shot().top);
  // The hours go on.
  TEST_ASSERT_EQUAL_UINT32(2, b.hours().at(midnight - kHour));
}

// A drifting clock that NTP puts right does not make "today" start late.
void test_drift_does_not_change_since() {
  Board b;
  const uint32_t midnight = local(2026, 12, 31, 0);
  setClock(midnight - 5);
  b.h.tick();
  run(b, 10);
  for (int i = 0; i < 20; i++) {
    run(b, kHour, 60);
    fakeClock.setUnix(fakeClock.unixTime() + 1);
    b.ask(1);
    TEST_ASSERT_EQUAL_UINT32(midnight, b.shot().since);
  }
  TEST_ASSERT_EQUAL_UINT32(20, b.shot().device[0].n);
}

void test_lists_that_reach_back_to_yesterday_start_again() {
  Board b;  // on since 23:00 without a clock, which comes at 01:00
  b.block("yesterday.example");
  run(b, 2 * kHour, 60);
  setClock(local(2027, 1, 1, 1));
  b.h.tick();
  TEST_ASSERT_EQUAL_UINT(0, b.shot().top);
  TEST_ASSERT_EQUAL_UINT32(local(2027, 1, 1, 1), b.shot().since);
  TEST_ASSERT_EQUAL_UINT32(1, b.hours().at(local(2026, 12, 31, 23)));

  // The same when another time zone moves midnight to later than the first of them.
  setUp();
  Board c;
  setClock(local(2026, 12, 31, 0));
  c.h.tick();
  run(c, 15 * kHour, 60);
  c.block("morning.example");
  fakeClock.setUtcOffset(0);  // 09:30 UTC: midnight was 5.5 h later than thought
  c.h.tick();
  TEST_ASSERT_EQUAL_UINT(0, c.shot().top);
  // And when it moves to earlier, they say since when they really count.
  setUp();
  Board d;
  fakeClock.setUtcOffset(0);
  const uint32_t midnight = local(2026, 12, 31, 0, 0, 0, 0);
  setClock(midnight - 10);
  d.h.tick();
  run(d, 20);
  d.block("a.example");
  run(d, 10 * kHour, 60);
  fakeClock.setUtcOffset(19800);
  d.h.tick();
  TEST_ASSERT_EQUAL_UINT(1, d.shot().top);
  TEST_ASSERT_UINT32_WITHIN(12, midnight, d.shot().since);
}

void test_more_devices_than_places() {
  Board b;
  setClock(local(2026, 12, 31, 10));
  b.h.tick();
  for (uint8_t i = 0; i < 40; i++) b.ask(100 + i, QueryOutcome::kCached, 1, "x", ip(10, 0, 0, i));
  // Somebody sends from thousands of made-up addresses.
  for (int i = 0; i < 5000; i++)
    b.ask(1, QueryOutcome::kCached, 1, "x", ip(10, 1, static_cast<uint8_t>(i >> 8), static_cast<uint8_t>(i)));
  const HistorySnapshot& s = b.shot();
  TEST_ASSERT_EQUAL_UINT(History::kDevicesShown, s.devices);
  for (size_t i = 0; i < s.devices; i++) {
    TEST_ASSERT_EQUAL_UINT32(ip(10, 0, 0, static_cast<uint8_t>(39 - i)), s.device[i].ip);
    TEST_ASSERT_EQUAL_UINT32(139 - i, s.device[i].n);
  }
}

// ---- privacy ----

void test_levels() {
  Board b(QueryLogLevel::kAnon);
  setClock(local(2026, 12, 31, 10));
  b.h.tick();
  b.block("a.example");
  const HistorySnapshot* s = &b.shot();
  TEST_ASSERT_EQUAL_UINT(0, s->devices);
  TEST_ASSERT_EQUAL_UINT(1, s->top);
  TEST_ASSERT_EQUAL_UINT32(0, s->name[0].client);
  TEST_ASSERT_TRUE(b.memory().find(std::string(reinterpret_cast<const char*>(&kPhone), 4)) ==
                   std::string::npos);

  fakeClock.advanceSeconds(60);
  b.h.setLevel(QueryLogLevel::kOff);  // at once, also what was there
  s = &b.shot();
  TEST_ASSERT_EQUAL_UINT(0, s->top);
  TEST_ASSERT_TRUE(b.memory().find("a.example") == std::string::npos);
  b.block("b.example");
  s = &b.shot();
  TEST_ASSERT_EQUAL_UINT(0, s->devices + s->top);
  TEST_ASSERT_TRUE(b.memory().find("b.example") == std::string::npos);
  TEST_ASSERT_EQUAL_UINT32(2, s->hour[0].t.b);  // numbers count at every level

  fakeClock.advanceSeconds(60);
  b.h.setLevel(QueryLogLevel::kFull);
  b.block("c.example");
  s = &b.shot();
  TEST_ASSERT_EQUAL_UINT(1, s->devices);
  TEST_ASSERT_EQUAL_UINT(1, s->top);
  TEST_ASSERT_EQUAL_UINT32(local(2026, 12, 31, 10, 2), s->since);  // not since midnight
  b.h.setLevel(QueryLogLevel::kFull);  // any other setting was saved: nothing happens
  TEST_ASSERT_EQUAL_UINT(1, b.shot().top);

  b.h.setLevel(QueryLogLevel::kAnon);
  s = &b.shot();
  TEST_ASSERT_EQUAL_UINT(0, s->devices + s->top);
  TEST_ASSERT_TRUE(b.memory().find(std::string(reinterpret_cast<const char*>(&kPhone), 4)) ==
                   std::string::npos);
}

void test_clear_the_log() {
  Board b;
  setClock(local(2026, 12, 31, 10));
  b.h.tick();
  b.block("a.example");
  fakeClock.advanceSeconds(90);
  b.h.clearLists();
  const HistorySnapshot& s = b.shot();
  TEST_ASSERT_EQUAL_UINT(0, s.devices + s.top);
  TEST_ASSERT_EQUAL_UINT32(1, s.hour[0].t.n);
  TEST_ASSERT_EQUAL_UINT32(local(2026, 12, 31, 10, 1, 30), s.since);
  TEST_ASSERT_TRUE(b.memory().find("a.example") == std::string::npos);
}

void test_no_memory() {
  StdLock lock;
  History h(nullptr, lock, fakeClock, QueryLogLevel::kFull, 1);
  std::unique_ptr<HistorySnapshot> s(new HistorySnapshot);
  uint8_t buf[History::kFileBytes];
  h.record(kPhone, "a", 1, QueryOutcome::kBlocked, 1);
  h.setLevel(QueryLogLevel::kOff);
  h.clearLists();
  h.tick();
  TEST_ASSERT_FALSE(h.available());
  TEST_ASSERT_FALSE(h.snapshot(*s));
  diag::HourTotals totals;
  TEST_ASSERT_FALSE(h.today(totals));
  TEST_ASSERT_EQUAL_UINT(0, h.save(buf));
  TEST_ASSERT_EQUAL_UINT(0, h.saveDays(buf));
  TEST_ASSERT_EQUAL_UINT32(0, h.dayChanges());
  TEST_ASSERT_FALSE(h.restoreDays(buf, sizeof(buf)));
  TEST_ASSERT_FALSE(h.restore(buf, sizeof(buf)));
}

// ---- the file ----

struct Disk {
  explicit Disk(Board& b) : file(b.h, fs(), fakeClock, {}, buf.data()) {}
  static MemFileSystem& fs() {
    static MemFileSystem f;
    return f;
  }
  std::vector<uint8_t> buf = std::vector<uint8_t>(History::kFileBytes);
  HistoryFile file;
};
const char* const kPath = "/history.bin";

void expectLoad(HistoryFile::Load want, HistoryFile::Load got) {
  TEST_ASSERT_EQUAL_INT(static_cast<int>(want), static_cast<int>(got));
}
void expectSave(HistoryFile::Save want, HistoryFile::Save got) {
  TEST_ASSERT_EQUAL_INT(static_cast<int>(want), static_cast<int>(got));
}

void test_totals_survive_a_restart() {
  Disk::fs() = MemFileSystem();
  std::map<uint32_t, uint32_t> before;
  diag::HourTotals last;
  {
    Board b;
    Disk d(b);
    expectLoad(HistoryFile::Load::kMissing, d.file.load());
    setClock(local(2026, 12, 20, 7, 13));
    b.h.tick();
    for (int i = 0; i < 230; i++) {
      b.block("secret.example", kTv, i % 7);
      b.ask(i % 3);
      run(b, kHour, 60);
    }
    b.ask(5, QueryOutcome::kCached, 333);
    before = b.hours();
    last = b.shot().hour[b.shot().hours - 1].t;
    expectSave(HistoryFile::Save::kSaved, d.file.saveNow());
    const auto* f = Disk::fs().get(kPath);
    TEST_ASSERT_NOT_NULL(f);
    TEST_ASSERT_LESS_OR_EQUAL(2 * 4096 - 8, f->size());  // two flash blocks
    const std::string text(f->begin(), f->end());
    TEST_ASSERT_TRUE(text.find("secret") == std::string::npos);  // numbers only
    TEST_ASSERT_TRUE(text.find(std::string(reinterpret_cast<const char*>(&kTv), 4)) == std::string::npos);
  }
  fakeClock.setSynced(false);
  const int64_t wall = fakeClock.unixTime();
  Board b;
  Disk d(b);
  expectLoad(HistoryFile::Load::kLoaded, d.file.load());
  b.ask(2, QueryOutcome::kCached, 100);  // before the clock is set
  TEST_ASSERT_EQUAL_UINT(0, b.shot().hours);
  setClock(static_cast<uint32_t>(wall) + 5);
  b.h.tick();
  before.rbegin()->second += 2;  // the same hour goes on
  TEST_ASSERT_TRUE(before == b.hours());
  const diag::HourTotals now = b.shot().hour[b.shot().hours - 1].t;
  TEST_ASSERT_TRUE(now.mUs == last.mUs + 200);
  TEST_ASSERT_EQUAL_UINT(1, b.shot().devices);  // the lists did not survive
  // The oldest hours still make room first.
  for (int i = 0; i < 30; i++) run(b, kHour, 60);
  const auto later = b.hours();
  TEST_ASSERT_EQUAL_UINT(History::kHours, later.size());
  TEST_ASSERT_EQUAL_UINT32(before.rbegin()->second, later.at(before.rbegin()->first));
}

void test_at_most_one_write_an_hour() {
  Disk::fs() = MemFileSystem();
  int writes = 0;
  Board b;
  Disk d(b);
  d.file.load();
  Disk::fs().onWrite = [&] { writes++; };
  setClock(local(2026, 12, 30, 7, 13));
  int saves = 0;
  for (int i = 0; i < 24 * 3600 / 10; i++) {
    fakeClock.advanceSeconds(10);
    b.h.tick();
    b.ask(1);
    // A clock that jumps around must not cause writes either.
    if (i % 100 == 0) fakeClock.setUnix(fakeClock.unixTime() + (i % 200 ? 7200 : -7200));
    if (d.file.tick() == HistoryFile::Save::kSaved) saves++;
  }
  TEST_ASSERT_LESS_OR_EQUAL(24, saves);
  TEST_ASSERT_GREATER_THAN(22, saves);
  // Nothing new: nothing written, not even before a restart.
  expectSave(HistoryFile::Save::kSaved, d.file.saveNow() == HistoryFile::Save::kFailed
                                            ? HistoryFile::Save::kFailed
                                            : HistoryFile::Save::kSaved);
  writes = 0;
  fakeClock.advanceSeconds(2 * kHour);
  b.h.tick();
  expectSave(HistoryFile::Save::kNothing, d.file.tick());
  expectSave(HistoryFile::Save::kNothing, d.file.saveNow());
  TEST_ASSERT_EQUAL_INT(0, writes);
  // A full or failing flash is tried once an hour, not on every tick.
  b.ask(1);
  Disk::fs().failOpenWrite = true;
  fakeClock.advanceSeconds(kHour);
  expectSave(HistoryFile::Save::kFailed, d.file.tick());
  fakeClock.advanceSeconds(kHour - 1);
  expectSave(HistoryFile::Save::kNothing, d.file.tick());
  Disk::fs().failOpenWrite = false;
  fakeClock.advanceSeconds(1);
  expectSave(HistoryFile::Save::kSaved, d.file.tick());
}

void test_nothing_saved_without_a_clock() {
  Disk::fs() = MemFileSystem();
  Board b;
  Disk d(b);
  d.file.load();
  b.ask(3);
  run(b, 2 * kHour, 60);
  expectSave(HistoryFile::Save::kNothing, d.file.tick());
  expectSave(HistoryFile::Save::kNothing, d.file.saveNow());
}

void test_damaged_files_are_dropped() {
  Disk::fs() = MemFileSystem();
  {
    Board b;
    Disk d(b);
    d.file.load();
    setClock(local(2026, 12, 30, 7, 13));
    b.h.tick();
    for (int i = 0; i < 5; i++) {
      b.ask(3);
      run(b, kHour, 60);
    }
    expectSave(HistoryFile::Save::kSaved, d.file.saveNow());
  }
  const std::vector<uint8_t> good = *Disk::fs().get(kPath);
  {
    Board b;
    Disk d(b);
    expectLoad(HistoryFile::Load::kLoaded, d.file.load());
    b.h.tick();
    TEST_ASSERT_EQUAL_UINT(6, b.hours().size());
    TEST_ASSERT_EQUAL_UINT32(3, b.hours().begin()->second);
  }
  std::vector<std::vector<uint8_t>> bad;
  for (size_t i = 0; i < good.size(); i++) {
    bad.push_back(good);
    bad.back()[i] ^= 1u << (i % 8);
  }
  for (const size_t n : {size_t{0}, size_t{1}, size_t{15}, size_t{16}, good.size() - 1})
    bad.emplace_back(good.begin(), good.begin() + static_cast<long>(n));
  bad.push_back(good);
  bad.back().push_back(0);
  bad.emplace_back(20000, 0xFF);
  std::mt19937 rnd(3);
  for (int i = 0; i < 50; i++) {
    bad.emplace_back(rnd() % 9000);
    for (uint8_t& c : bad.back()) c = static_cast<uint8_t>(rnd());
  }
  for (const auto& f : bad) {
    Disk::fs().put(kPath, f);
    Board b;
    Disk d(b);
    expectLoad(HistoryFile::Load::kDropped, d.file.load());
    b.h.tick();
    b.ask(1);
    TEST_ASSERT_EQUAL_UINT(1, b.hours().size());
    expectSave(HistoryFile::Save::kSaved, d.file.saveNow());  // and replaced
    TEST_ASSERT_TRUE(f != *Disk::fs().get(kPath));
  }
  // A read error is no reason to stop either.
  Disk::fs().put(kPath, good);
  Disk::fs().shortReadPath = kPath;
  Disk::fs().shortReadAt = 40;
  Board b;
  Disk d(b);
  expectLoad(HistoryFile::Load::kDropped, d.file.load());
  Disk::fs().shortReadPath.clear();
  b.h.tick();
  b.ask(1);
  expectSave(HistoryFile::Save::kSaved, d.file.saveNow());
}

const char* const kDayPath = "/days.bin";

// One night without power: the days survive, and the one it cut is known to be incomplete.
void test_days_survive_a_restart_with_a_gap() {
  Disk::fs() = MemFileSystem();
  {
    Board b;
    Disk d(b);
    d.file.load();
    setClock(local(2026, 12, 1, 0));
    b.h.tick();
    live(b, 19 * 24 + 20, 3);
    expectSave(HistoryFile::Save::kSaved, d.file.saveNow());
    TEST_ASSERT_LESS_OR_EQUAL(4096, Disk::fs().get(kDayPath)->size());
  }
  fakeClock.setSynced(false);
  fakeClock.advanceSeconds(3 * 86400);  // off from the 20th, 20:00 to the 23rd, 20:00
  Board b;
  Disk d(b);
  expectLoad(HistoryFile::Load::kLoaded, d.file.load());
  TEST_ASSERT_EQUAL_UINT(0, finished(b).size());  // what day is it?
  fakeClock.setSynced(true);
  b.h.tick();
  auto days = finished(b);
  TEST_ASSERT_EQUAL_UINT(20, days.size());  // the 21st and the 22nd are missing, not zero
  expectDay(days[0], date(2026, 12, 1), 72, 24, 24);
  expectDay(days[19], date(2026, 12, 20), 60, 21, 24);
  live(b, 4, 3);
  days = finished(b);
  TEST_ASSERT_EQUAL_UINT(21, days.size());
  expectDay(days[20], date(2026, 12, 23), 12, 4, 24);
}

// Version 1.0.0 only writes the file of hours: its 8 days become days, the first of them in part.
void test_update_from_1_0_0_and_back() {
  Disk::fs() = MemFileSystem();
  {
    Board b;
    Disk d(b);
    d.file.load();
    setClock(local(2026, 12, 1, 0));
    b.h.tick();
    live(b, 15 * 24 + 10, 3);
    d.file.saveNow();
  }
  TEST_ASSERT_TRUE(Disk::fs().remove(kDayPath));
  const std::vector<uint8_t> old = *Disk::fs().get(kPath);
  Board b;
  Disk d(b);
  expectLoad(HistoryFile::Load::kLoaded, d.file.load());
  b.h.tick();
  const auto days = finished(b);
  TEST_ASSERT_EQUAL_UINT(9, days.size());
  for (size_t i = 1; i < 9; i++) expectDay(days[i], static_cast<uint16_t>(date(2026, 12, 7) + i), 72, 24, 24);
  TEST_ASSERT_EQUAL_UINT(date(2026, 12, 7), days[0].date);
  TEST_ASSERT_TRUE(days[0].hours < 24 && days[0].n == 3u * days[0].hours);
  TEST_ASSERT_EQUAL_UINT(History::kHours, b.hours().size());
  // Saved without a new lookup, and the file of hours is left as 1.0.0 wrote it.
  expectSave(HistoryFile::Save::kSaved, d.file.saveNow());
  TEST_ASSERT_NOT_NULL(Disk::fs().get(kDayPath));
  TEST_ASSERT_TRUE(old == *Disk::fs().get(kPath));
  // What 1.0.0 checks of the file we write: magic, version 1, and a length that fits the count.
  b.ask(1);
  expectSave(HistoryFile::Save::kSaved, d.file.saveNow());
  const std::vector<uint8_t> f = *Disk::fs().get(kPath);
  TEST_ASSERT_EQUAL_MEMORY("ADHT\1\0\0\0", f.data(), 8);
  TEST_ASSERT_EQUAL_UINT(16 + 38 * util::readU32Le(&f[8]), f.size());
}

// Writes, not changed content: they are what wears the flash.
void test_days_are_written_once_a_day() {
  Disk::fs() = MemFileSystem();
  int hours = 0, days = 0;
  Board b;
  Disk d(b);
  d.file.load();
  // Each save creates the .new file, seen here as the file that is there while something is written.
  Disk::fs().onWrite = [&] {
    days += Disk::fs().get("/days.bin.new") != nullptr;
    hours += Disk::fs().get("/history.bin.new") != nullptr;
  };
  setClock(local(2026, 12, 1, 0));
  b.h.tick();
  for (int i = 0; i < 20 * 24; i++) {
    live(b, 1, 1);
    d.file.tick();
  }
  TEST_ASSERT_GREATER_THAN(470, hours);
  TEST_ASSERT_EQUAL_INT(20, days);
  // Restarts in a row add none.
  for (int i = 0; i < 5; i++) {
    b.ask(1);
    d.file.saveNow();
    Board again;
    Disk e(again);
    expectLoad(HistoryFile::Load::kLoaded, e.file.load());
    again.h.tick();
    again.ask(1);
    e.file.saveNow();
  }
  TEST_ASSERT_EQUAL_INT(20, days);
}

// Only the days can't be written: the hours are saved, and the days are tried again.
void test_a_failed_write_of_the_days() {
  Disk::fs() = MemFileSystem();
  Board b;
  Disk d(b);
  d.file.load();
  setClock(local(2026, 12, 1, 0));
  b.h.tick();
  live(b, 24, 1);
  Disk::fs().corruptWritePath = "/days.bin.new";
  expectSave(HistoryFile::Save::kFailed, d.file.saveNow());
  TEST_ASSERT_NOT_NULL(Disk::fs().get(kPath));
  TEST_ASSERT_NULL(Disk::fs().get(kDayPath));
  Disk::fs().corruptWritePath.clear();
  expectSave(HistoryFile::Save::kSaved, d.file.saveNow());  // without a new lookup
  TEST_ASSERT_NOT_NULL(Disk::fs().get(kDayPath));
  expectSave(HistoryFile::Save::kNothing, d.file.saveNow());
}

// The days can't be read at boot: they are left alone, and come back with the first read that works.
void test_days_that_could_not_be_read_are_not_lost() {
  for (const bool opens : {false, true}) {
    setUp();
    Disk::fs() = MemFileSystem();
    {
      Board b;
      Disk d(b);
      d.file.load();
      setClock(local(2026, 12, 1, 0));
      b.h.tick();
      live(b, 25 * 24, 1);
      d.file.saveNow();
    }
    const std::vector<uint8_t> good = *Disk::fs().get(kDayPath);
    if (opens) {
      Disk::fs().shortReadPath = kDayPath;
      Disk::fs().shortReadAt = 40;
    } else {
      Disk::fs().failReadPath = kDayPath;
    }
    Board b;
    Disk d(b);
    expectLoad(HistoryFile::Load::kDropped, d.file.load());
    b.h.tick();
    TEST_ASSERT_LESS_THAN(10, finished(b).size());  // what the hours give
    live(b, 24, 1);
    expectSave(HistoryFile::Save::kFailed, d.file.saveNow());
    TEST_ASSERT_TRUE(good == *Disk::fs().get(kDayPath));
    Disk::fs().shortReadPath.clear();
    Disk::fs().failReadPath.clear();
    b.ask(1);
    expectSave(HistoryFile::Save::kSaved, d.file.saveNow());
    const auto all = finished(b);
    TEST_ASSERT_EQUAL_UINT(26, all.size());
    for (size_t i = 0; i < 26; i++)
      expectDay(all[i], static_cast<uint16_t>(date(2026, 12, 1) + i), 24, 24, 24);
    Board after;
    Disk e(after);
    expectLoad(HistoryFile::Load::kLoaded, e.file.load());
    after.h.tick();
    TEST_ASSERT_EQUAL_UINT(26, finished(after).size());
  }
}

// It can never be read: after a day of tries it is given up, or no new day would be kept any more.
void test_days_that_can_never_be_read_are_given_up() {
  Disk::fs() = MemFileSystem();
  Board b;
  {
    Board old;
    Disk d(old);
    d.file.load();
    setClock(local(2026, 12, 1, 0));
    old.h.tick();
    live(old, 48, 1);
    d.file.saveNow();
  }
  const std::vector<uint8_t> good = *Disk::fs().get(kDayPath);
  Disk::fs().failReadPath = kDayPath;
  Disk d(b);
  d.file.load();
  b.h.tick();
  for (int i = 1; i < 24; i++) {
    live(b, 1, 1);
    expectSave(HistoryFile::Save::kFailed, d.file.saveNow());
    TEST_ASSERT_TRUE(good == *Disk::fs().get(kDayPath));
  }
  live(b, 1, 1);
  expectSave(HistoryFile::Save::kSaved, d.file.saveNow());
  Disk::fs().failReadPath.clear();
  Board after;
  Disk e(after);
  expectLoad(HistoryFile::Load::kLoaded, e.file.load());
  after.h.tick();
  TEST_ASSERT_EQUAL_UINT(3, finished(after).size());
}

// Read late, after the time zone has changed: a day added up in the new zone stays as it is.
void test_days_read_late_do_not_replace_those_of_a_new_zone() {
  Disk::fs() = MemFileSystem();
  {
    Board b;
    Disk d(b);
    d.file.load();
    setClock(local(2026, 12, 1, 0));
    b.h.tick();
    for (int i = 0; i < 20 * 24; i++) live(b, 1, 1 + i % 7);
    d.file.saveNow();
  }
  Disk::fs().failReadPath = kDayPath;
  fakeClock.setUtcOffset(0);
  Board b;
  Disk d(b);
  d.file.load();
  b.h.tick();
  const auto before = finished(b);
  TEST_ASSERT_GREATER_THAN(5, before.size());
  Disk::fs().failReadPath.clear();
  b.ask(1);
  d.file.saveNow();
  const auto all = finished(b);
  TEST_ASSERT_GREATER_THAN(before.size(), all.size());
  for (const auto& x : before) {
    const auto at = std::find_if(all.begin(), all.end(), [&x](const auto& y) { return y.date == x.date; });
    TEST_ASSERT_TRUE(at != all.end());
    TEST_ASSERT_EQUAL_UINT32(x.start, at->start);
    TEST_ASSERT_EQUAL_UINT32(x.n, at->n);
  }
}

// The hours are lost, then the time zone changes: nobody knows better, so the days stay.
void test_a_new_time_zone_after_the_hours_were_lost() {
  Disk::fs() = MemFileSystem();
  {
    Board b;
    Disk d(b);
    d.file.load();
    setClock(local(2026, 12, 1, 0));
    b.h.tick();
    live(b, 30 * 24, 1);
    d.file.saveNow();
  }
  TEST_ASSERT_TRUE(Disk::fs().remove(kPath));
  Board b;
  Disk d(b);
  d.file.load();
  b.h.tick();
  TEST_ASSERT_EQUAL_UINT(30, finished(b).size());
  fakeClock.setUtcOffset(0);
  b.h.tick();
  // Yesterday may go (a new zone moves an hour by about a day), and today can be what was yesterday.
  TEST_ASSERT_GREATER_OR_EQUAL(28, finished(b).size());
}

// The hours can be older than the days after a crash: a day never gets smaller by it.
void test_days_do_not_shrink_after_a_crash() {
  Disk::fs() = MemFileSystem();
  std::vector<uint8_t> hours;
  {
    Board b;
    Disk d(b);
    d.file.load();
    setClock(local(2026, 12, 1, 0));
    b.h.tick();
    live(b, 23, 1);
    b.ask(1);
    d.file.saveNow();
    hours = *Disk::fs().get(kPath);
    live(b, 1, 50);
    d.file.saveNow();
  }
  Disk::fs().put(kPath, hours);
  Board b;
  Disk d(b);
  d.file.load();
  b.h.tick();
  expectDay(finished(b).at(0), date(2026, 12, 1), 74, 24, 24);
}

void test_damaged_day_files_are_dropped() {
  Disk::fs() = MemFileSystem();
  {
    Board b;
    Disk d(b);
    d.file.load();
    setClock(local(2026, 12, 1, 0));
    b.h.tick();
    live(b, 12 * 24, 1);
    d.file.saveNow();
  }
  const std::vector<uint8_t> good = *Disk::fs().get(kDayPath), hours = *Disk::fs().get(kPath);
  std::vector<std::vector<uint8_t>> bad;
  for (size_t i = 0; i < good.size(); i++) {
    bad.push_back(good);
    bad.back()[i] ^= 1u << (i % 8);
  }
  for (const size_t n : {size_t{0}, size_t{1}, size_t{15}, size_t{16}, good.size() - 1})
    bad.emplace_back(good.begin(), good.begin() + static_cast<long>(n));
  bad.push_back(good);
  bad.back().push_back(0);
  bad.push_back(hours);
  bad.emplace_back(20000, 0xFF);
  for (const auto& f : bad) {
    Disk::fs().put(kDayPath, f);
    Board b;
    Disk d(b);
    expectLoad(HistoryFile::Load::kDropped, d.file.load());
    b.h.tick();
    TEST_ASSERT_EQUAL_UINT(History::kHours, b.hours().size());  // the hours are still good
    const size_t left = finished(b).size();
    TEST_ASSERT_TRUE(left == 8 || left == 9);  // as far as the hours reach
    expectSave(HistoryFile::Save::kSaved, d.file.saveNow());
    TEST_ASSERT_TRUE(f != *Disk::fs().get(kDayPath));
  }
  // The other way round: the days don't need the hours.
  Disk::fs().put(kDayPath, good);
  Disk::fs().put(kPath, {1, 2, 3});
  Board b;
  Disk d(b);
  expectLoad(HistoryFile::Load::kDropped, d.file.load());
  b.h.tick();
  TEST_ASSERT_EQUAL_UINT(12, finished(b).size());
}

void test_days_stay_at_every_level_and_hold_no_names() {
  Disk::fs() = MemFileSystem();
  Board b;
  Disk d(b);
  d.file.load();
  setClock(local(2026, 12, 1, 0));
  b.h.tick();
  b.block("secret.example", kTv, 3);
  live(b, 24, 1);
  b.h.clearLists();
  for (const QueryLogLevel l : {QueryLogLevel::kAnon, QueryLogLevel::kOff, QueryLogLevel::kFull}) {
    b.h.setLevel(l);
    TEST_ASSERT_EQUAL_UINT32(27, finished(b).at(0).n);
  }
  d.file.saveNow();
  const auto* f = Disk::fs().get(kDayPath);
  TEST_ASSERT_EQUAL_UINT(32, f->size());  // one day: 16 bytes after the header
  const std::string text(f->begin(), f->end());
  TEST_ASSERT_TRUE(text.find("secret") == std::string::npos);
  TEST_ASSERT_TRUE(text.find(std::string(reinterpret_cast<const char*>(&kTv), 4)) == std::string::npos);
}

// ---- a device with a new address ----

void test_counts_follow_a_new_address() {
  Board b;
  setClock(local(2026, 12, 31, 10));
  b.h.tick();
  const uint32_t moved = ip(192, 168, 1, 77), away = ip(0, 1, 0, 1);
  b.block("ads.example", kPhone, 3);
  b.ask(2, QueryOutcome::kCached, 100, "x", kTv);
  b.h.addressChanged(kPhone, moved);  // nothing counted for it yet
  b.block("ads.example", moved);
  b.block("ads.example", kTv);
  HistorySnapshot s = b.shot();
  TEST_ASSERT_EQUAL(2, s.devices);
  TEST_ASSERT_EQUAL_UINT32(moved, s.device[0].ip);
  TEST_ASSERT_EQUAL(4, s.device[0].n);
  TEST_ASSERT_EQUAL(4, s.device[0].b);
  TEST_ASSERT_EQUAL_UINT32(moved, s.name[0].client);
  // Two devices swap their addresses: nothing is mixed up.
  b.h.addressChanged(kTv, away);
  b.h.addressChanged(moved, kTv);
  b.h.addressChanged(away, moved);
  s = b.shot();
  TEST_ASSERT_EQUAL(2, s.devices);
  TEST_ASSERT_EQUAL_UINT32(kTv, s.device[0].ip);
  TEST_ASSERT_EQUAL(4, s.device[0].n);
  TEST_ASSERT_EQUAL_UINT32(moved, s.device[1].ip);
  TEST_ASSERT_EQUAL(3, s.device[1].n);
  TEST_ASSERT_EQUAL_UINT32(kTv, s.name[0].client);
  // Counted for both: one row.
  b.h.addressChanged(moved, kTv);
  s = b.shot();
  TEST_ASSERT_EQUAL(1, s.devices);
  TEST_ASSERT_EQUAL(7, s.device[0].n);
  TEST_ASSERT_EQUAL(5, s.device[0].b);
  TEST_ASSERT_EQUAL(5, s.name[0].count);
  b.h.addressChanged(ip(1, 1, 1, 1), ip(2, 2, 2, 2));  // unknown: nothing
  TEST_ASSERT_EQUAL(1, b.shot().devices);
}

// ---- the answer ----

struct TextBuffer {
  std::string text;
  size_t limit = SIZE_MAX;
  int reserves = 0;
  size_t length() const { return text.size(); }
  bool reserve(size_t n) {
    reserves++;
    if (n > limit) return false;
    text.reserve(n);
    return true;
  }
  bool concat(const char* data, size_t len) {
    text.append(data, len);
    return true;
  }
};

bool describe(uint32_t client, clients::DeviceView& out) {
  const uint8_t m[6] = {0xaa, 0xbb, 0xcc, 0xdd, 0xee, 0x0f};
  memcpy(out.key.mac, m, 6);
  out.key.hasMac = true;
  strcpy(out.name, "Dana's \"phone\"");
  out.type = clients::DeviceType::kPhone;
  return client == kPhone;
}

void test_json() {
  Board b;
  const uint32_t ten = local(2026, 12, 31, 10);
  setClock(ten + 100);
  b.h.tick();
  b.block("ads.example", kPhone, 3);
  b.ask(1, QueryOutcome::kCached, 700, "x", kTv);
  b.ask(2, QueryOutcome::kForwarded, 20400, "x", kTv);
  b.block("we\"ird\\.example", kTv);
  TextBuffer out;
  TEST_ASSERT_TRUE(diag::writeHistoryJson(out, b.shot(), kTv, describe));
  const std::string t = std::to_string(ten), now = std::to_string(ten + 100);
  const std::string want =
      "{\"now\":" + now + ",\"you\":\"192.168.1.31\",\"hours\":[[" + t +
      ",7,4,1,2,1,1,41]],\"days\":[],\"today\":{\"since\":" + now +
      ",\"names\":true,\"devicesOn\":true,\"devices\":["
      "{\"ip\":\"192.168.1.31\",\"mac\":\"\",\"n\":4,\"b\":1,\"name\":\"\",\"type\":\"\"},"
      "{\"ip\":\"192.168.1.20\",\"mac\":\"aa:bb:cc:dd:ee:0f\",\"n\":3,\"b\":3,"
      "\"name\":\"Dana's \\\"phone\\\"\",\"type\":\"phone\"}],"
      "\"top\":[{\"d\":\"ads.example\",\"n\":3,\"ip\":\"192.168.1.20\","
      "\"name\":\"Dana's \\\"phone\\\"\"},"
      "{\"d\":\"we\\\"ird\\\\.example\",\"n\":1,\"ip\":\"192.168.1.31\",\"name\":\"\"}]}}";
  TEST_ASSERT_EQUAL_STRING(want.c_str(), out.text.c_str());

  // A day later: the day it was, known from 10:00 on.
  run(b, 86400, 60);
  out = TextBuffer{};
  diag::writeHistoryJson(out, b.shot(), kTv, describe);
  TEST_ASSERT_TRUE(out.text.find("]],\"days\":[[" + std::to_string(date(2026, 12, 31)) +
                                 ",7,4,14,24]],\"today\":{") != std::string::npos);

  b.h.setLevel(QueryLogLevel::kAnon);
  b.block("ads.example");
  out = TextBuffer{};
  diag::writeHistoryJson(out, b.shot(), kTv, describe);
  TEST_ASSERT_TRUE(out.text.find("\"names\":true,\"devicesOn\":false,\"devices\":[],\"top\":[{\"d\":"
                                 "\"ads.example\",\"n\":1,\"ip\":\"\",\"name\":\"\"}]") != std::string::npos);
  b.h.setLevel(QueryLogLevel::kOff);
  out = TextBuffer{};
  diag::writeHistoryJson(out, b.shot(), kTv, describe);
  TEST_ASSERT_TRUE(out.text.find("\"names\":false,\"devicesOn\":false,\"devices\":[],\"top\":[]") !=
                   std::string::npos);

  Board unset;
  out = TextBuffer{};
  fakeClock.setSynced(false);
  diag::writeHistoryJson(out, unset.shot(), 0, describe);
  TEST_ASSERT_EQUAL_STRING(
      "{\"now\":0,\"you\":\"\",\"hours\":[],\"days\":[],\"today\":{\"since\":0,\"names\":true,\"devicesOn\":"
      "true,"
      "\"devices\":[],\"top\":[]}}",
      out.text.c_str());
}

// The longest answer there can be still needs one allocation.
void test_json_is_bounded() {
  std::unique_ptr<HistorySnapshot> s(new HistorySnapshot);
  s->now = s->since = UINT32_MAX;
  s->level = QueryLogLevel::kFull;
  s->hours = History::kHours;
  s->days = History::kDays;
  s->devices = History::kDevicesShown;
  s->top = History::kTopShown;
  for (size_t i = 0; i < s->hours; i++) {
    diag::HourTotals t;
    t.n = t.b = t.m = t.f = UINT32_MAX;
    t.bUs = t.mUs = t.fUs = UINT64_MAX - 500;
    s->hour[i] = {UINT32_MAX, t};
  }
  for (size_t i = 0; i < s->days; i++) s->day[i] = {UINT16_MAX, 24, 25, 0, UINT32_MAX, UINT32_MAX};
  for (size_t i = 0; i < s->devices; i++) s->device[i] = {ip(255, 255, 255, 255), UINT32_MAX, UINT32_MAX};
  for (size_t i = 0; i < s->top; i++) {
    s->name[i].count = UINT32_MAX;
    s->name[i].client = ip(255, 255, 255, 255);
    s->name[i].len = dns::kMaxNameText;
    memset(s->name[i].name, '"', dns::kMaxNameText);
  }
  TextBuffer out;
  TEST_ASSERT_TRUE(diag::writeHistoryJson(out, *s, UINT32_MAX, [](uint32_t, clients::DeviceView& v) {
    memset(v.key.mac, 0xFF, 6);
    v.key.hasMac = true;
    memset(v.name, '"', clients::kMaxNameBytes);
    v.type = clients::DeviceType::kSpeaker;
    return true;
  }));
  TEST_ASSERT_EQUAL_INT(1, out.reserves);
  TEST_ASSERT_LESS_OR_EQUAL(diag::kHistoryJsonMax, out.text.size());
  TextBuffer none;
  none.limit = 100;
  TEST_ASSERT_FALSE(diag::writeHistoryJson(none, *s, 0, describe));
}

// ---- several tasks ----

void test_writers_and_a_reader_in_threads() {
  Board b;
  setClock(local(2026, 12, 31, 10));
  b.h.tick();
  constexpr uint32_t kEach = 30000;
  std::atomic<int> running{3};
  std::vector<std::thread> tasks;
  for (uint8_t w = 0; w < 3; w++)
    tasks.emplace_back([&, w] {
      for (uint32_t i = 0; i < kEach; i++) {
        const std::string n = "n" + std::to_string(i % 900) + ".example";
        b.h.record(ip(10, 0, 0, w), n.data(), n.size(),
                   i % 2 ? QueryOutcome::kBlocked : QueryOutcome::kCached, 10);
      }
      running--;
    });
  std::vector<uint8_t> buf(History::kFileBytes);
  while (running) {
    const HistorySnapshot& s = b.shot();
    TEST_ASSERT_EQUAL_UINT(1, s.hours);
    TEST_ASSERT_TRUE(s.hour[0].t.n >= s.hour[0].t.b + s.hour[0].t.m);
    b.h.save(buf.data());
    b.h.tick();
    b.h.clearLists();
  }
  for (std::thread& t : tasks) t.join();
  TEST_ASSERT_EQUAL_UINT32(3 * kEach, b.shot().hour[0].t.n);
}

}  // namespace

int main(int, char**) {
  UNITY_BEGIN();
  top_names_tests::run();
  RUN_TEST(test_outcomes_and_answer_times);
  RUN_TEST(test_a_bedtime_is_counted_but_its_names_are_not_the_most_blocked);
  RUN_TEST(test_hour_changes_on_time_without_a_tick);
  RUN_TEST(test_an_hour_without_lookups_is_there);
  RUN_TEST(test_a_week_and_more_keeps_the_last_192_hours);
  RUN_TEST(test_today_is_since_local_midnight);
  RUN_TEST(test_no_clock_then_set);
  RUN_TEST(test_hours_without_a_clock_are_placed_later);
  RUN_TEST(test_two_weeks_without_a_clock_stay_bounded);
  RUN_TEST(test_small_steps_at_a_full_hour);
  RUN_TEST(test_wrong_clock_does_not_lose_hours);
  RUN_TEST(test_days_of_23_and_25_hours);
  RUN_TEST(test_clock_changes_at_midnight);
  RUN_TEST(test_midnight_that_comes_twice);
  RUN_TEST(test_half_hour_clock_change);
  RUN_TEST(test_hours_of_a_clock_that_was_ahead_do_not_come_back);
  RUN_TEST(test_ahead_hours_with_a_drifting_clock);
  RUN_TEST(test_a_clock_behind_for_a_while_keeps_the_running_hour);
  RUN_TEST(test_a_reader_starts_again_when_the_lists_change);
  RUN_TEST(test_a_new_hour_while_early_hours_are_placed);
  RUN_TEST(test_time_zone_changed_in_the_settings);
  RUN_TEST(test_days_are_added_up_when_they_end);
  RUN_TEST(test_the_last_30_finished_days_are_shown);
  RUN_TEST(test_finished_days_of_23_and_25_hours);
  RUN_TEST(test_days_follow_a_new_time_zone);
  RUN_TEST(test_old_days_stay_in_a_new_time_zone);
  RUN_TEST(test_a_wrong_clock_does_not_lose_days);
  RUN_TEST(test_a_day_that_ended_too_early);
  RUN_TEST(test_a_day_that_ends_twice);
  RUN_TEST(test_made_up_days_make_room_first);
  RUN_TEST(test_the_oldest_day_makes_room_before_later_ones);
  RUN_TEST(test_a_made_up_day_is_erased_when_it_begins);
  RUN_TEST(test_a_reader_starts_again_when_a_day_ends);
  RUN_TEST(test_days_without_a_clock_come_later);
  RUN_TEST(test_full_counters_stay_full);
  RUN_TEST(test_no_overflow_at_1000_a_second_for_8_days);
  RUN_TEST(test_devices_and_names_of_today);
  RUN_TEST(test_midnight_starts_the_lists_again);
  RUN_TEST(test_drift_does_not_change_since);
  RUN_TEST(test_lists_that_reach_back_to_yesterday_start_again);
  RUN_TEST(test_more_devices_than_places);
  RUN_TEST(test_levels);
  RUN_TEST(test_clear_the_log);
  RUN_TEST(test_no_memory);
  RUN_TEST(test_totals_survive_a_restart);
  RUN_TEST(test_at_most_one_write_an_hour);
  RUN_TEST(test_nothing_saved_without_a_clock);
  RUN_TEST(test_damaged_files_are_dropped);
  RUN_TEST(test_days_survive_a_restart_with_a_gap);
  RUN_TEST(test_update_from_1_0_0_and_back);
  RUN_TEST(test_days_are_written_once_a_day);
  RUN_TEST(test_a_failed_write_of_the_days);
  RUN_TEST(test_days_that_could_not_be_read_are_not_lost);
  RUN_TEST(test_days_that_can_never_be_read_are_given_up);
  RUN_TEST(test_days_read_late_do_not_replace_those_of_a_new_zone);
  RUN_TEST(test_a_new_time_zone_after_the_hours_were_lost);
  RUN_TEST(test_days_do_not_shrink_after_a_crash);
  RUN_TEST(test_damaged_day_files_are_dropped);
  RUN_TEST(test_days_stay_at_every_level_and_hold_no_names);
  RUN_TEST(test_counts_follow_a_new_address);
  RUN_TEST(test_json);
  RUN_TEST(test_json_is_bounded);
  RUN_TEST(test_writers_and_a_reader_in_threads);
  return UNITY_END();
}
