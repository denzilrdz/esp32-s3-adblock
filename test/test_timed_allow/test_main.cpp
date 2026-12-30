// Tests for lib/core/rules/timed_allow ("Allow for 1 hour"): time rules (restart, unsynced
// clock, clock steps, the last moment), limits, the file, and failed saves.

#include <unity.h>

#include <cstring>
#include <memory>
#include <string>
#include <vector>

#include "fakes/fake_clock.h"
#include "fakes/mem_file_system.h"
#include "rules/timed_allow.h"
#include "util/safe_file.h"

using rules::RuleStatus;
using rules::TimedAllowTable;

namespace {

constexpr int64_t kUnix = 1798000000;
constexpr const char* kPath = "/allow_until.txt";

// The device around the table, as src/app/blocklist_manager does it: plan, save, apply.
struct Device {
  FakeClock clock;
  MemFileSystem fs;
  std::unique_ptr<TimedAllowTable> table;
  std::unique_ptr<util::SafeFile> file;
  int saves = 0;

  explicit Device(bool synced = true) {
    clock.setUnix(kUnix);
    boot(synced);
  }

  // A restart: monotonic time starts over, the wall clock is unknown until it is synced.
  void boot(bool synced) {
    const int64_t unixNow = clock.unixTime();
    clock = FakeClock{};
    clock.setUnix(unixNow);
    clock.setSynced(synced);
    table.reset(new TimedAllowTable());
    file.reset(new util::SafeFile(fs, kPath));
    load();
    tick();
  }
  bool load() {
    std::string text;
    const bool ok = file->load([&](const char* p, size_t n) {
      text.append(p, n);
      return true;
    }) != util::LoadResult::kFailed;
    table->parse(text.data(), ok ? text.size() : util::wholeLines(text.data(), text.size()));
    return ok;
  }
  rules::AllowClock now() const { return rules::readAllowClock(clock); }
  bool write(const TimedAllowTable::Edit* edit) {
    std::vector<char> buf(TimedAllowTable::kMaxTextBytes);
    const uint32_t gen = table->changes();
    const size_t n = table->serialize(edit, now().nowMs, buf.data(), buf.size());
    saves++;
    if (!file->save(buf.data(), n)) return false;
    table->markSaved(gen);
    return true;
  }
  RuleStatus commit(const TimedAllowTable::Edit& e) {
    if (e.status != RuleStatus::kOk) return e.status;
    if (e.save && !write(&e)) return RuleStatus::kNotSaved;
    table->apply(e, now().nowMs);
    return RuleStatus::kOk;
  }
  RuleStatus add(const char* d, uint32_t s) { return commit(table->planAdd(d, strlen(d), s, now())); }
  RuleStatus remove(const char* d) { return commit(table->planRemove(d, strlen(d))); }
  TimedAllowTable::Tick tick() { return table->tick(now()); }
  // Both parts of the device's periodic work.
  void tickAndSave() {
    tick();
    if (table->unsaved()) write(nullptr);
  }
  // In force, i.e. in the published rule set after a tick.
  bool allows(const char* d) {
    tick();
    uint32_t left;
    return table->active(d, strlen(d), now().nowMs, left);
  }
  uint32_t left(const char* d) {
    uint32_t s = 0;
    return table->active(d, strlen(d), now().nowMs, s) ? s : 0;
  }
  std::string text() const {
    const MemFileSystem::Bytes* b = fs.get(kPath);
    return b ? std::string(b->begin(), b->end()) : std::string();
  }
};

void expectStatus(RuleStatus want, RuleStatus got) {
  TEST_ASSERT_EQUAL(static_cast<int>(want), static_cast<int>(got));
}

}  // namespace

void setUp() {}
void tearDown() {}

static void test_durations() {
  uint32_t s = 0;
  const auto ok = [&](const char* t) { return rules::parseAllowSeconds(t, strlen(t), s); };
  TEST_ASSERT_TRUE(ok("60"));
  TEST_ASSERT_EQUAL_UINT32(60, s);
  TEST_ASSERT_TRUE(ok("86400"));
  TEST_ASSERT_EQUAL_UINT32(86400, s);
  for (const char* t : {"", "0", "59", "86401", "-60", "+60", "60s", " 60", "3600.0", "0x3c", "4294967356",
                        "18446744073709551676"})
    TEST_ASSERT_FALSE_MESSAGE(ok(t), t);
}

static void test_ends_at_its_last_moment() {
  Device d;
  expectStatus(RuleStatus::kOk, d.add("example.com", 3600));
  TEST_ASSERT_TRUE(d.allows("example.com"));
  TEST_ASSERT_FALSE(d.allows("ample.com"));
  TEST_ASSERT_EQUAL_UINT32(3600, d.left("example.com"));
  d.clock.advanceMs(3600 * 1000 - 1);
  TEST_ASSERT_TRUE(d.allows("example.com"));
  TEST_ASSERT_EQUAL_UINT32(1, d.left("example.com"));
  d.clock.advanceMs(1);
  const TimedAllowTable::Tick t = d.tick();
  TEST_ASSERT_TRUE(t.changed());
  TEST_ASSERT_EQUAL(1, t.ended);
  TEST_ASSERT_FALSE(d.allows("example.com"));
  TEST_ASSERT_FALSE(d.tick().changed());  // nothing more to publish
  TEST_ASSERT_EQUAL(0, d.table->size());
}

static void test_monotonic_time_beyond_32_bits() {
  Device d;
  d.clock.advanceMs(0xFFFFFFFFull - 30000);  // 49.7 days: a 32-bit millisecond count wraps
  expectStatus(RuleStatus::kOk, d.add("example.com", 60));
  d.clock.advanceMs(59999);
  TEST_ASSERT_TRUE(d.allows("example.com"));
  d.clock.advanceMs(1);
  TEST_ASSERT_FALSE(d.allows("example.com"));
}

static void test_adding_again_restarts_the_time() {
  Device d;
  d.add("example.com", 3600);
  d.clock.advanceSeconds(3000);
  expectStatus(RuleStatus::kOk, d.add("example.com", 600));  // also when that is shorter
  TEST_ASSERT_EQUAL(1, d.table->size());
  TEST_ASSERT_EQUAL_UINT32(600, d.left("example.com"));
  expectStatus(RuleStatus::kOk, d.add("example.com", 7200));
  TEST_ASSERT_EQUAL_UINT32(7200, d.left("example.com"));
  d.boot(true);
  TEST_ASSERT_EQUAL_UINT32(7200, d.left("example.com"));  // the file followed
}

static void test_restart_gives_back_the_rest_once_the_clock_is_synced() {
  Device d;
  d.add("example.com", 3600);
  d.clock.advanceSeconds(600);
  d.boot(false);
  TEST_ASSERT_FALSE(d.allows("example.com"));
  rules::TimedAllowView v[TimedAllowTable::kMax];
  TEST_ASSERT_EQUAL(1, d.table->list(v, TimedAllowTable::kMax, d.now().nowMs));
  TEST_ASSERT_TRUE(v[0].pending);
  TEST_ASSERT_EQUAL_UINT32(0, v[0].secondsLeft);
  d.clock.advanceSeconds(60);  // Wi-Fi and NTP
  TEST_ASSERT_FALSE(d.tick().changed());
  d.clock.setSynced(true);
  const TimedAllowTable::Tick t = d.tick();
  TEST_ASSERT_TRUE(t.changed());
  TEST_ASSERT_EQUAL(1, t.started);
  TEST_ASSERT_EQUAL_UINT32(2940, d.left("example.com"));
  d.clock.advanceSeconds(2940);
  TEST_ASSERT_FALSE(d.allows("example.com"));
}

static void test_restart_after_the_end() {
  for (const uint32_t off : {3599u, 3600u, 3601u}) {
    Device d;
    d.add("example.com", 3600);
    d.clock.advanceSeconds(off);
    d.boot(false);
    d.clock.setSynced(true);
    TEST_ASSERT_EQUAL(off < 3600 ? 1 : 0, d.tick().started);
    TEST_ASSERT_EQUAL(off < 3600, d.allows("example.com"));
    // What ended while the board was off leaves the file too.
    d.tickAndSave();
    TEST_ASSERT_EQUAL(off < 3600, !d.text().empty());
  }
}

static void test_added_without_a_clock_lasts_for_this_run() {
  Device d(false);
  expectStatus(RuleStatus::kOk, d.add("example.com", 3600));
  TEST_ASSERT_TRUE(d.allows("example.com"));
  TEST_ASSERT_EQUAL(0, d.saves);  // nothing a restart could use
  d.clock.advanceSeconds(10);
  d.clock.setSynced(true);  // a later sync neither ends it nor makes it survive
  d.tickAndSave();
  TEST_ASSERT_EQUAL_UINT32(3590, d.left("example.com"));
  TEST_ASSERT_EQUAL_STRING("", d.text().c_str());
  d.add("other.com", 3600);  // nor does the next save of the others
  TEST_ASSERT_NULL(strstr(d.text().c_str(), "example.com"));
  d.boot(true);
  TEST_ASSERT_FALSE(d.allows("example.com"));
  TEST_ASSERT_TRUE(d.allows("other.com"));
}

static void test_this_run_only_replaces_a_saved_one() {
  Device d;
  d.add("example.com", 86400);
  d.boot(false);
  // Waiting for the clock: the new entry must not leave the old one in the file.
  expectStatus(RuleStatus::kOk, d.add("example.com", 60));
  TEST_ASSERT_TRUE(d.allows("example.com"));
  TEST_ASSERT_EQUAL_STRING("", d.text().c_str());
  d.clock.setSynced(true);
  TEST_ASSERT_EQUAL_UINT32(60, d.left("example.com"));
}

static void test_a_clock_step_changes_nothing_in_this_run() {
  for (const int64_t step : {int64_t{-90000}, int64_t{-1800}, int64_t{1800}, int64_t{400000000}}) {
    Device d;
    d.add("example.com", 3600);
    d.clock.advanceSeconds(600);
    d.clock.setUnix(d.clock.unixTime() + step);
    TEST_ASSERT_TRUE(d.allows("example.com"));
    TEST_ASSERT_EQUAL_UINT32(3000, d.left("example.com"));
    d.clock.advanceSeconds(3000);
    TEST_ASSERT_FALSE(d.allows("example.com"));
  }
}

static void test_a_clock_step_then_a_restart_never_adds_time() {
  // The clock was wrong when the rule was added, and NTP put it right later.
  for (const int64_t step : {int64_t{-86400 * 365}, int64_t{-1800}, int64_t{-3}, int64_t{1800}}) {
    Device d;
    d.add("example.com", 3600);
    d.clock.advanceSeconds(3000);
    d.clock.setUnix(d.clock.unixTime() + step);
    d.tickAndSave();  // the saved end follows the clock
    d.clock.advanceSeconds(100);
    d.boot(true);
    TEST_ASSERT_TRUE(d.allows("example.com"));
    TEST_ASSERT_UINT32_WITHIN(1, 500, d.left("example.com"));
  }
}

static void test_a_clock_set_back_across_a_restart_drops_the_rule() {
  // Before the time it was added at: how much time has passed is unknown.
  for (const int64_t back : {int64_t{601}, int64_t{86400}}) {
    Device d;
    d.add("example.com", 3600);
    d.clock.advanceSeconds(600);
    d.clock.setUnix(d.clock.unixTime() - back);
    d.boot(true);
    TEST_ASSERT_FALSE(d.allows("example.com"));
    d.tickAndSave();
    TEST_ASSERT_EQUAL_STRING("", d.text().c_str());
  }
}

static void test_a_wrong_clock_after_a_restart_never_adds_time() {
  // 24 h from kUnix, a restart after 20 h; the clock comes up as kUnix + 1 h.
  constexpr int64_t kHour = 3600;
  for (const int64_t corrected : {23 * kHour, 24 * kHour - 1, 24 * kHour, 30 * kHour}) {
    Device d;
    d.add("example.com", 24 * kHour);
    const std::string saved = d.text();
    d.clock.setUnix(kUnix + kHour);
    d.boot(true);
    TEST_ASSERT_TRUE(d.allows("example.com"));
    d.clock.advanceSeconds(600);
    d.clock.setUnix(kUnix + corrected);
    const TimedAllowTable::Tick t = d.tick();
    const bool stays = corrected < 24 * kHour;
    TEST_ASSERT_EQUAL(stays ? 0 : 1, t.ended);
    TEST_ASSERT_EQUAL(!stays, t.changed());
    TEST_ASSERT_EQUAL(stays, d.allows("example.com"));
    d.tickAndSave();
    TEST_ASSERT_EQUAL_STRING(stays ? saved.c_str() : "", d.text().c_str());
    if (!stays) continue;
    TEST_ASSERT_EQUAL_UINT32(24 * kHour - corrected, d.left("example.com"));
    d.clock.advanceSeconds(24 * kHour - corrected);
    TEST_ASSERT_FALSE(d.allows("example.com"));
  }
}

static void test_a_restored_rule_never_gets_a_later_end() {
  // Whatever the clock does: small steps that add up, back and forth, more restarts.
  Device d;
  d.add("example.com", 86400);
  int64_t until = kUnix + 86400;
  d.boot(true);
  uint32_t left = d.left("example.com");
  const int64_t steps[] = {2, 2, 2, -5000, 1, 7000, -1, 2, 300, -40};
  for (int i = 0; i < 40; i++) {
    if (i % 7 == 6) d.boot(true);
    d.clock.setUnix(d.clock.unixTime() + steps[i % 10]);
    d.tickAndSave();
    if (!d.allows("example.com")) break;  // ended early: allowed after such steps
    TEST_ASSERT_TRUE(d.clock.unixTime() + d.left("example.com") <= until);
    const std::string text = d.text();
    const int64_t saved = std::stoll(text.substr(text.rfind(' ') + 1));
    TEST_ASSERT_TRUE(saved <= until);
    until = saved;
    if (i % 7 != 6) TEST_ASSERT_TRUE(d.left("example.com") <= left);
    left = d.left("example.com");
  }
  // Added again it is a new rule: its own time counts from now on.
  d.add("example.com", 3600);
  d.clock.setUnix(d.clock.unixTime() + 90000);
  TEST_ASSERT_TRUE(d.allows("example.com"));
  TEST_ASSERT_EQUAL_UINT32(3600, d.left("example.com"));
}

static void test_a_restored_rule_ends_early_rather_than_late() {
  // Stepped back during the run: it ends on time, as before.
  Device d;
  d.add("example.com", 3600);
  d.clock.advanceSeconds(1000);
  d.boot(true);
  d.clock.setUnix(d.clock.unixTime() - 500);
  TEST_ASSERT_TRUE(d.allows("example.com"));
  TEST_ASSERT_EQUAL_UINT32(2600, d.left("example.com"));
  d.clock.advanceSeconds(2600);
  TEST_ASSERT_FALSE(d.allows("example.com"));
}

static void test_an_ended_rule_leaves_the_file() {
  Device d;
  d.add("example.com", 60);
  d.add("other.com", 3600);
  d.tickAndSave();
  TEST_ASSERT_EQUAL(2, d.saves);  // nothing to do between the edits
  d.clock.advanceSeconds(60);
  d.tickAndSave();
  TEST_ASSERT_EQUAL(3, d.saves);
  TEST_ASSERT_NULL(strstr(d.text().c_str(), "example.com"));
  TEST_ASSERT_NOT_NULL(strstr(d.text().c_str(), "other.com"));
  // So a clock set back after a restart can't bring it back.
  d.clock.setUnix(d.clock.unixTime() - 30);
  d.boot(true);
  TEST_ASSERT_FALSE(d.allows("example.com"));
}

static void test_small_clock_corrections_are_not_written() {
  Device d;
  d.add("example.com", 86400);
  const int saves = d.saves;
  for (int i = 0; i < 2000; i++) {
    d.clock.advanceMs(1700);  // seconds and milliseconds drift against each other
    if (i % 100 == 0) d.clock.setUnix(d.clock.unixTime() + (i % 200 ? 1 : -1));
    d.tickAndSave();
  }
  TEST_ASSERT_EQUAL(saves, d.saves);
}

static void test_limit() {
  Device d;
  char name[32];
  for (size_t i = 0; i < TimedAllowTable::kMax; i++) {
    snprintf(name, sizeof(name), "n%u.example", static_cast<unsigned>(i));
    expectStatus(RuleStatus::kOk, d.add(name, i ? 3600 : 60));
  }
  TEST_ASSERT_EQUAL(32, d.table->size());
  expectStatus(RuleStatus::kListFull, d.add("one-more.example", 60));
  expectStatus(RuleStatus::kOk, d.add("n5.example", 7200));  // already in it
  d.clock.advanceSeconds(60);                                // n0 has ended, even if no tick has noticed
  expectStatus(RuleStatus::kOk, d.add("one-more.example", 60));
  TEST_ASSERT_EQUAL(32, d.table->size());
  TEST_ASSERT_FALSE(d.allows("n0.example"));
}

static void test_the_longest_names_fit_the_file() {
  Device d;
  for (size_t i = 0; i < TimedAllowTable::kMax; i++) {
    std::string n(253, 'a');
    n[1] = n[60] = n[120] = n[180] = '.';
    n[2] = static_cast<char>('a' + i % 26);
    n[3] = static_cast<char>('a' + i / 26);
    expectStatus(RuleStatus::kOk, d.add(n.c_str(), 86400));
  }
  d.boot(true);
  TEST_ASSERT_EQUAL(32, d.table->size());
}

static void test_remove() {
  Device d;
  d.add("example.com", 3600);
  expectStatus(RuleStatus::kNotFound, d.remove("other.com"));
  expectStatus(RuleStatus::kOk, d.remove("example.com"));
  TEST_ASSERT_FALSE(d.allows("example.com"));
  TEST_ASSERT_EQUAL_STRING("", d.text().c_str());
  expectStatus(RuleStatus::kNotFound, d.remove("example.com"));

  d.add("example.com", 3600);  // also while it waits for the clock
  d.boot(false);
  expectStatus(RuleStatus::kOk, d.remove("example.com"));
  d.boot(true);
  TEST_ASSERT_FALSE(d.allows("example.com"));
}

static void test_a_failed_save_changes_nothing() {
  Device d;
  d.add("example.com", 3600);
  const std::string before = d.text();
  d.fs.failOpenWrite = true;
  expectStatus(RuleStatus::kNotSaved, d.add("other.com", 3600));
  expectStatus(RuleStatus::kNotSaved, d.add("example.com", 60));
  expectStatus(RuleStatus::kNotSaved, d.remove("example.com"));
  TEST_ASSERT_FALSE(d.allows("other.com"));
  TEST_ASSERT_EQUAL_UINT32(3600, d.left("example.com"));
  TEST_ASSERT_EQUAL_STRING(before.c_str(), d.text().c_str());
  // The end doesn't wait for flash, and the file is still to be written.
  d.clock.advanceSeconds(3600);
  TEST_ASSERT_FALSE(d.allows("example.com"));
  d.tickAndSave();
  TEST_ASSERT_TRUE(d.table->unsaved());
  d.fs.failOpenWrite = false;
  d.tickAndSave();
  TEST_ASSERT_FALSE(d.table->unsaved());
  TEST_ASSERT_EQUAL_STRING("", d.text().c_str());
}

static void test_a_file_that_is_not_read_completely_is_never_saved_over() {
  Device d;
  d.add("example.com", 3600);
  d.add("other.com", 3600);
  const std::string before = d.text();
  d.fs.shortReadPath = kPath;
  d.fs.shortReadAt = before.size() - 4;
  d.boot(true);
  TEST_ASSERT_TRUE(d.file->loadIncomplete());
  TEST_ASSERT_TRUE(d.allows("example.com"));  // the whole lines apply
  TEST_ASSERT_FALSE(d.allows("other.com"));   // not a number cut short
  expectStatus(RuleStatus::kNotSaved, d.add("third.com", 60));
  TEST_ASSERT_EQUAL_STRING(before.c_str(), d.text().c_str());
  d.fs.shortReadPath.clear();
  TEST_ASSERT_TRUE(d.load());
  TEST_ASSERT_TRUE(d.allows("other.com"));
}

static void test_a_change_during_a_save_is_saved_next() {
  Device d;
  d.add("short.com", 60);
  const auto e = d.table->planAdd("example.com", 11, 3600, d.now());
  TEST_ASSERT_TRUE(d.write(&e));
  d.clock.advanceSeconds(60);
  TEST_ASSERT_EQUAL(1, d.tick().ended);  // another task, before the edit is applied
  d.table->apply(e, d.now().nowMs);
  TEST_ASSERT_TRUE(d.table->unsaved());
  TEST_ASSERT_TRUE(d.allows("example.com"));
  TEST_ASSERT_FALSE(d.allows("short.com"));
}

static void test_a_permanent_rule_takes_over() {
  Device d;
  d.add("example.com", 3600);
  d.add("other.com", 3600);
  const auto permanent = [](const char* n, size_t len) { return len == 11 && !memcmp(n, "example.com", 11); };
  TEST_ASSERT_EQUAL(1, d.table->dropIf(permanent));
  TEST_ASSERT_FALSE(d.allows("example.com"));
  TEST_ASSERT_TRUE(d.table->unsaved());
  d.tickAndSave();
  TEST_ASSERT_NULL(strstr(d.text().c_str(), "example.com"));
  TEST_ASSERT_EQUAL(0, d.table->dropIf(permanent));
  TEST_ASSERT_FALSE(d.table->unsaved());
}

static void test_bad_lines_are_skipped() {
  Device d;
  const std::string u = std::to_string(kUnix), end = std::to_string(kUnix + 600);
  std::string text;
  const auto line = [&](const std::string& s) { text += s + "\n"; };
  line("");
  line("example.com");
  line("a.example.com " + end);
  line("b.example.com " + end + " " + u);                            // ends before it starts
  line("c.example.com " + u + " " + std::to_string(kUnix + 86401));  // more than 24 h
  line("d.example.com " + u + " " + end + " x");
  line("e.example.com -" + u + " " + end);
  line("f.example.com " + u + " 99999999999999999999999999");
  line("nodot " + u + " " + end);
  line("G.example.com " + u + " " + end);  // not in normal form: no firmware wrote it
  line(std::string(400, 'h') + ".com " + u + " " + end);
  line("good.example.com " + u + " " + end);
  line("good.example.com " + u + " " + std::to_string(kUnix + 60));  // the first one counts
  text += "last.example.com " + u + " " + end;                       // no newline
  TEST_ASSERT_EQUAL(2, d.table->parse(text.data(), text.size()));
  TEST_ASSERT_TRUE(d.allows("good.example.com"));
  TEST_ASSERT_EQUAL_UINT32(600, d.left("good.example.com"));
  TEST_ASSERT_TRUE(d.allows("last.example.com"));

  text.clear();
  for (int i = 0; i < 40; i++) line("n" + std::to_string(i) + ".example " + u + " " + end);
  TEST_ASSERT_EQUAL(32, d.table->parse(text.data(), text.size()));
}

int main(int, char**) {
  UNITY_BEGIN();
  RUN_TEST(test_durations);
  RUN_TEST(test_ends_at_its_last_moment);
  RUN_TEST(test_monotonic_time_beyond_32_bits);
  RUN_TEST(test_adding_again_restarts_the_time);
  RUN_TEST(test_restart_gives_back_the_rest_once_the_clock_is_synced);
  RUN_TEST(test_restart_after_the_end);
  RUN_TEST(test_added_without_a_clock_lasts_for_this_run);
  RUN_TEST(test_this_run_only_replaces_a_saved_one);
  RUN_TEST(test_a_clock_step_changes_nothing_in_this_run);
  RUN_TEST(test_a_clock_step_then_a_restart_never_adds_time);
  RUN_TEST(test_a_clock_set_back_across_a_restart_drops_the_rule);
  RUN_TEST(test_a_wrong_clock_after_a_restart_never_adds_time);
  RUN_TEST(test_a_restored_rule_never_gets_a_later_end);
  RUN_TEST(test_a_restored_rule_ends_early_rather_than_late);
  RUN_TEST(test_an_ended_rule_leaves_the_file);
  RUN_TEST(test_small_clock_corrections_are_not_written);
  RUN_TEST(test_limit);
  RUN_TEST(test_the_longest_names_fit_the_file);
  RUN_TEST(test_remove);
  RUN_TEST(test_a_failed_save_changes_nothing);
  RUN_TEST(test_a_file_that_is_not_read_completely_is_never_saved_over);
  RUN_TEST(test_a_change_during_a_save_is_saved_next);
  RUN_TEST(test_a_permanent_rule_takes_over);
  RUN_TEST(test_bad_lines_are_skipped);
  return UNITY_END();
}
