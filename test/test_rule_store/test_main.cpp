// Tests for lib/core/rules/rule_store: the two custom rule lists with their files and what
// lookups use, also after a start that left them on flash. And rules/rules_json.

#include <unity.h>

#include <cstring>
#include <memory>
#include <string>
#include <vector>

#include "blocklist/index.h"
#include "blocklist/matcher.h"
#include "fakes/capturing_logger.h"
#include "fakes/fake_clock.h"
#include "fakes/heap_memory.h"
#include "fakes/mem_file_system.h"
#include "rules/rule_store.h"
#include "rules/rules_json.h"

using rules::RuleListPtr;
using rules::RuleStatus;
using rules::RuleStore;

static constexpr const char* kBlock = "/custom.txt";
static constexpr const char* kAllow = "/allow.txt";
static constexpr const char* kTimed = "/allow_until.txt";
// The allow rule is an exception to the block rule: without it "good" is blocked too.
static const std::string kBlockText = "example.com\n";
static const std::string kAllowText = "good.example.com\n";

struct CountingLock final : hal::ILock {
  void lock() override {
    TEST_ASSERT_FALSE(held);
    held = true;
  }
  void unlock() override { held = false; }
  bool held = false;
};

struct Rig {
  MemFileSystem fs;
  blocklist::IndexHolder index;
  blocklist::Matcher matcher{index};
  CountingLock lock;
  CapturingLogger log;
  FakeClock clock;
  RuleStore store{fs, {}, HeapMemory::get(), matcher, lock, log, clock};

  Rig() {
    put(kBlock, kBlockText);
    put(kAllow, kAllowText);
    clock.setUnix(1798000000);
    clock.setSynced(true);
  }
  void put(const char* path, const std::string& text) {
    fs.put(path, MemFileSystem::Bytes(text.begin(), text.end()));
  }
  std::string file(const char* path) {
    const auto it = fs.files().find(path);
    return it == fs.files().end() ? "<no file>" : std::string(it->second.begin(), it->second.end());
  }
  // "b": blocked by a rule, "a": allowed by a rule, "-": no rule.
  const char* verdict(const char* name) {
    const blocklist::MatchResult m = matcher.match(name, strlen(name));
    return m == blocklist::MatchResult::kBlocked ? "b" : m == blocklist::MatchResult::kAllowed ? "a" : "-";
  }
  std::string list(bool allow) {
    const RuleListPtr l = store.list(allow);
    return l->bytes() ? std::string(l->text(), l->bytes()) : "";
  }
};

void setUp() {
  HeapMemory::reset();
}
void tearDown() {
  HeapMemory::reset();
  TEST_ASSERT_EQUAL(0, HeapMemory::used);
}

static rules::Rule rule(const char* s) {
  return {s, strlen(s)};
}

static RuleListPtr listOf(const char* name) {
  auto l = std::make_shared<rules::RuleList>(HeapMemory::get());
  l->add(rule(name));
  return l;
}

static void expect(RuleStatus want, RuleStatus got) {
  TEST_ASSERT_EQUAL(static_cast<int>(want), static_cast<int>(got));
}

static void expectText(const std::string& want, const std::string& got) {
  TEST_ASSERT_EQUAL_STRING(want.c_str(), got.c_str());
}

static void expectProblems(bool skipped, bool block, bool allow, const RuleStore& s) {
  const rules::RuleProblems p = s.problems();
  TEST_ASSERT_EQUAL(skipped, p.skipped);
  TEST_ASSERT_EQUAL(block, p.blockIncomplete);
  TEST_ASSERT_EQUAL(allow, p.allowIncomplete);
}

static void expectBothActive(Rig& r) {
  TEST_ASSERT_EQUAL_STRING("b", r.verdict("ads.example.com"));
  TEST_ASSERT_EQUAL_STRING("a", r.verdict("good.example.com"));
  expectProblems(false, false, false, r.store);
}

static void expectNothingActive(Rig& r) {
  TEST_ASSERT_EQUAL_STRING("-", r.verdict("ads.example.com"));
  TEST_ASSERT_EQUAL_STRING("-", r.verdict("good.example.com"));
  TEST_ASSERT_EQUAL(0, r.store.list(false)->count());
  TEST_ASSERT_EQUAL(0, r.store.list(true)->count());
  expectProblems(true, false, false, r.store);
}

static void test_normal_start_and_edits() {
  Rig r;
  r.store.begin(true);
  expectBothActive(r);
  expect(RuleStatus::kOk, r.store.add(false, rule("b.net")));
  expect(RuleStatus::kOk, r.store.add(false, rule("b.net")));  // already there
  expectText("example.com\nb.net\n", r.file(kBlock));
  TEST_ASSERT_EQUAL_STRING("b", r.verdict("b.net"));
  expect(RuleStatus::kOk, r.store.remove(true, rule("good.example.com")));
  expect(RuleStatus::kNotFound, r.store.remove(true, rule("good.example.com")));
  expectText("", r.file(kAllow));
  TEST_ASSERT_EQUAL_STRING("b", r.verdict("good.example.com"));
  expect(RuleStatus::kOk, r.store.replace(false, listOf("c.org")));
  expectText("c.org\n", r.file(kBlock));
  TEST_ASSERT_EQUAL_STRING("-", r.verdict("example.com"));
}

static void test_a_failed_save_changes_nothing() {
  Rig r;
  r.store.begin(true);
  const RuleListPtr before = r.store.list(false);
  r.fs.failOpenWrite = true;
  expect(RuleStatus::kNotSaved, r.store.add(false, rule("b.net")));
  expect(RuleStatus::kNotSaved, r.store.replace(true, listOf("c.org")));
  TEST_ASSERT_TRUE(before == r.store.list(false));
  expectBothActive(r);
}

static void test_no_memory_for_an_edit_changes_nothing() {
  Rig r;
  r.store.begin(true);
  HeapMemory::limit = HeapMemory::used;
  expect(RuleStatus::kNoMemory, r.store.add(false, rule("b.net")));
  expectText(kBlockText, r.file(kBlock));
  expectBothActive(r);
}

static void test_a_skipped_start_uses_no_rule_and_says_so() {
  Rig r;
  r.store.begin(false);
  expectNothingActive(r);
  expectText(kBlockText, r.file(kBlock));
  TEST_ASSERT_EQUAL(1, r.log.count(hal::LogLevel::kError, "not loaded"));

  Rig none;  // nothing stored: nothing is missing
  none.fs.remove(kBlock);
  none.fs.remove(kAllow);
  none.store.begin(false);
  expectProblems(false, false, false, none.store);
  expect(RuleStatus::kOk, none.store.add(false, rule("b.net")));
  expectText("b.net\n", none.file(kBlock));
}

// Whatever comes first brings back both lists: a block rule must not return without the
// allow rule that is its exception.
static void test_the_first_use_after_a_skipped_start_loads_both_lists() {
  for (int what = 0; what < 7; what++) {
    Rig r;
    r.store.begin(false);
    switch (what) {
      case 0: expect(RuleStatus::kOk, r.store.add(false, rule("b.net"))); break;
      case 1: expect(RuleStatus::kOk, r.store.add(true, rule("b.net"))); break;
      case 2: expect(RuleStatus::kNotFound, r.store.remove(false, rule("b.net"))); break;
      case 3: expect(RuleStatus::kNotFound, r.store.remove(true, rule("b.net"))); break;
      case 4: expectText(kBlockText, std::string(r.store.complete(false)->text(), kBlockText.size())); break;
      case 5: expectText(kAllowText, std::string(r.store.complete(true)->text(), kAllowText.size())); break;
      default: expect(RuleStatus::kOk, r.store.reload());
    }
    expectBothActive(r);
    TEST_ASSERT_EQUAL(0, r.file(kBlock).find(kBlockText));
    TEST_ASSERT_EQUAL(0, r.file(kAllow).find(kAllowText));
  }
}

static void test_an_import_of_one_list_after_a_skipped_start_brings_back_the_other() {
  Rig r;
  r.store.begin(false);
  expect(RuleStatus::kOk, r.store.replace(false, listOf("example.com")));
  expectBothActive(r);
  Rig a;
  a.store.begin(false);
  expect(RuleStatus::kOk, a.store.replace(true, listOf("other.example.com")));
  TEST_ASSERT_EQUAL_STRING("b", a.verdict("good.example.com"));
  TEST_ASSERT_EQUAL_STRING("a", a.verdict("other.example.com"));
  expectProblems(false, false, false, a.store);
}

// Out of memory at any point of the reload: still off as a whole, files untouched, and the
// answer is "no memory", not "the file can't be read, import one".
static void test_no_memory_after_a_skipped_start_keeps_both_lists_off() {
  int refused = 0;
  for (size_t room = 0;; room++) {
    Rig r;
    r.store.begin(false);
    HeapMemory::limit = HeapMemory::used + room;
    const RuleStatus st = r.store.reload();
    if (st == RuleStatus::kOk) {
      expectBothActive(r);
      break;
    }
    refused++;
    expect(RuleStatus::kNoMemory, st);
    expectNothingActive(r);
    expect(RuleStatus::kNoMemory, r.store.add(false, rule("b.net")));
    expect(RuleStatus::kNoMemory, r.store.replace(true, listOf("b.net")));
    TEST_ASSERT_NULL(r.store.complete(true).get());
    expectNothingActive(r);
    expectText(kBlockText, r.file(kBlock));
    expectText(kAllowText, r.file(kAllow));
    HeapMemory::reset();
    expect(RuleStatus::kOk, r.store.reload());
    expectBothActive(r);
  }
  TEST_ASSERT_GREATER_THAN(20, refused);
}

// One file is damaged. The other list works; the state shows the damage.
static void test_a_damaged_other_list_after_a_skipped_start_is_shown() {
  Rig r;
  r.put(kAllow, "good.example.com\nlost.example.com\n");
  r.store.begin(false);
  r.fs.shortReadPath = kAllow;
  r.fs.shortReadAt = 20;
  expect(RuleStatus::kOk, r.store.add(false, rule("b.net")));
  expectProblems(false, false, true, r.store);
  TEST_ASSERT_EQUAL(1, r.log.count(hal::LogLevel::kError, "cannot read all allow rules"));
  TEST_ASSERT_EQUAL_STRING("a", r.verdict("good.example.com"));  // what could be read applies
  expect(RuleStatus::kNotLoaded, r.store.add(true, rule("b.net")));
  TEST_ASSERT_NULL(r.store.complete(true).get());
  TEST_ASSERT_NOT_NULL(r.store.complete(false).get());
  expect(RuleStatus::kNotLoaded, r.store.reload());
  r.fs.shortReadPath.clear();
  expect(RuleStatus::kOk, r.store.reload());
  expectProblems(false, false, false, r.store);
  TEST_ASSERT_EQUAL_STRING("a", r.verdict("lost.example.com"));
}

static void test_a_damaged_list_at_a_normal_start() {
  Rig r;
  r.put(kBlock, "example.com\nlost.net\n");
  r.fs.shortReadPath = kBlock;
  r.fs.shortReadAt = 14;
  r.store.begin(true);
  expectProblems(false, true, false, r.store);
  expectText("example.com\n", r.list(false));
  // The retry of an edit fails for lack of memory: that is what it says.
  r.fs.shortReadPath.clear();
  HeapMemory::limit = HeapMemory::used;
  expect(RuleStatus::kNoMemory, r.store.add(false, rule("b.net")));
  expectText("example.com\n", r.list(false));
  expectProblems(false, true, false, r.store);
  HeapMemory::reset();
  // An import replaces it without reading it.
  r.fs.shortReadPath = kBlock;
  r.fs.shortReadAt = 14;
  auto next = listOf("new.net");
  expect(RuleStatus::kOk, r.store.replace(false, next));
  expectProblems(false, false, false, r.store);
}

// A list that was cut short is read again, but memory runs out somewhere on the way. The next
// edit must not take the short list for the whole one and save it over the file.
static void test_no_memory_while_reading_again_never_loses_a_rule() {
  int refused = 0;
  for (size_t room = 0;; room++) {
    Rig r;
    r.put(kBlock, "example.com\nlost.net");  // also without a newline at the end
    r.fs.shortReadPath = kBlock;
    r.fs.shortReadAt = 14;
    r.store.begin(true);
    r.fs.shortReadPath.clear();
    HeapMemory::limit = HeapMemory::used + room;
    const RuleStatus st = r.store.reload();
    HeapMemory::reset();
    expectProblems(false, st != RuleStatus::kOk, false, r.store);
    expect(RuleStatus::kOk, r.store.add(false, rule("b.net")));
    expectText("example.com\nlost.net\nb.net\n", r.file(kBlock));
    if (st == RuleStatus::kOk) break;
    expect(RuleStatus::kNoMemory, st);
    refused++;
  }
  TEST_ASSERT_GREATER_THAN(20, refused);
}

// ---- allow rules with an end (rules/timed_allow.h) next to the lists ----

static constexpr int64_t kUnix = 1798000000;

static std::string span(const char* name, int64_t from, int64_t until) {
  return std::string(name) + " " + std::to_string(from) + " " + std::to_string(until) + "\n";
}

static RuleStatus addTimed(Rig& r, const char* name, uint32_t seconds) {
  bool thisRunOnly;
  return r.store.addTimed(rule(name), seconds, thisRunOnly);
}

static diag::WhyMatch why(Rig& r, const char* name) {
  blocklist::MatchTrace t;
  const diag::WhyMatch m = r.store.explain(name, strlen(name), t);
  // The answer is what a real query gets.
  TEST_ASSERT_EQUAL(static_cast<int>(r.matcher.match(name, strlen(name))), static_cast<int>(m.result));
  return m;
}

static size_t timedCount(Rig& r) {
  util::Block<rules::TimedAllowView> v(HeapMemory::get());
  TEST_ASSERT_TRUE(r.store.timedAllows(v));
  return v.size();
}

static void test_patterns_live_in_the_same_files() {
  Rig r;
  r.store.begin(true);
  expect(RuleStatus::kOk, r.store.add(false, rule("pix*.example")));
  expect(RuleStatus::kOk, r.store.add(true, rule("*pixel*")));
  expectText(std::string(kBlockText) + "pix*.example\n", r.file(kBlock));
  TEST_ASSERT_EQUAL_STRING("b", r.verdict("a.pix1.example"));
  TEST_ASSERT_EQUAL_STRING("a", r.verdict("pixel.example"));
  TEST_ASSERT_FALSE(why(r, "pixel.example").timed);
  // A timed rule doesn't touch them.
  expect(RuleStatus::kOk, addTimed(r, "pix1.example", 60));
  TEST_ASSERT_EQUAL_STRING("a", r.verdict("a.pix1.example"));
  TEST_ASSERT_TRUE(why(r, "a.pix1.example").timed);
  TEST_ASSERT_FALSE(why(r, "pixel.example").timed);  // the pattern, not a part of the name
  r.clock.advanceSeconds(60);
  r.store.tickTimed();
  TEST_ASSERT_EQUAL_STRING("b", r.verdict("a.pix1.example"));
  // After a restart.
  blocklist::Matcher matcher(r.index);
  RuleStore again(r.fs, {}, HeapMemory::get(), matcher, r.lock, r.log, r.clock);
  again.begin(true);
  TEST_ASSERT_TRUE(matcher.match("a.pix1.example", 14) == blocklist::MatchResult::kBlocked);
  TEST_ASSERT_TRUE(matcher.match("pixel.example", 13) == blocklist::MatchResult::kAllowed);
  // No memory for one more pattern: nothing changes, neither on flash nor for lookups.
  for (size_t room = 0, done = 0; !done; room += 64) {
    TEST_ASSERT_LESS_THAN(100000, room);
    HeapMemory::limit = HeapMemory::used + room;
    const RuleStatus st = r.store.add(false, rule("more*"));
    HeapMemory::limit = SIZE_MAX;
    done = st == RuleStatus::kOk;
    if (!done) expect(RuleStatus::kNoMemory, st);
    TEST_ASSERT_EQUAL_STRING(done ? "b" : "-", r.verdict("more.example"));
    TEST_ASSERT_EQUAL_STRING("b", r.verdict("a.pix1.example"));
    TEST_ASSERT_EQUAL_STRING("a", r.verdict("pixel.example"));
  }
  expect(RuleStatus::kOk, r.store.remove(false, rule("more*")));
  expect(RuleStatus::kOk, r.store.remove(false, rule("pix*.example")));
  TEST_ASSERT_EQUAL_STRING("-", r.verdict("a.pix1.example"));
  expectText(kBlockText, r.file(kBlock));
}

static void test_timed_rules_apply_and_end() {
  Rig r;
  r.store.begin(true);
  bool thisRunOnly = true;
  expect(RuleStatus::kOk, r.store.addTimed(rule("ads.example.com"), 60, thisRunOnly));
  TEST_ASSERT_FALSE(thisRunOnly);
  expectText(span("ads.example.com", kUnix, kUnix + 60), r.file(kTimed));
  TEST_ASSERT_EQUAL_STRING("a", r.verdict("x.ads.example.com"));
  TEST_ASSERT_TRUE(why(r, "x.ads.example.com").timed);
  TEST_ASSERT_EQUAL_UINT32(60, why(r, "x.ads.example.com").secondsLeft);
  TEST_ASSERT_EQUAL(1, timedCount(r));
  r.clock.advanceSeconds(60);
  r.store.tickTimed();
  TEST_ASSERT_EQUAL_STRING("b", r.verdict("x.ads.example.com"));
  TEST_ASSERT_EQUAL(0, timedCount(r));
  r.store.saveTimedChanges();
  expectText("", r.file(kTimed));
}

static void test_a_permanent_allow_rule_wins_over_a_timed_one() {
  Rig r;
  r.store.begin(true);
  expect(RuleStatus::kOk, addTimed(r, "ads.example.com", 60));
  expect(RuleStatus::kOk, r.store.add(true, rule("ads.example.com")));
  expectText("", r.file(kTimed));
  expect(RuleStatus::kOk, addTimed(r, "ads.example.com", 60));  // stays permanent
  TEST_ASSERT_EQUAL(0, timedCount(r));
  r.clock.advanceSeconds(61);
  r.store.tickTimed();
  TEST_ASSERT_EQUAL_STRING("a", r.verdict("ads.example.com"));
  TEST_ASSERT_FALSE(why(r, "ads.example.com").timed);
  // Also from an import, and removing takes either kind.
  expect(RuleStatus::kOk, addTimed(r, "b.example.com", 60));
  expect(RuleStatus::kOk, r.store.replace(true, listOf("b.example.com")));
  TEST_ASSERT_EQUAL(0, timedCount(r));
  expect(RuleStatus::kOk, addTimed(r, "c.example.com", 60));
  expect(RuleStatus::kOk, r.store.remove(true, rule("c.example.com")));
  TEST_ASSERT_EQUAL_STRING("b", r.verdict("c.example.com"));
  expect(RuleStatus::kNotFound, r.store.remove(true, rule("c.example.com")));
}

// The supervisor ticks while a list is written to flash, for seconds. The sets for that list
// were made before: they must not bring the ended rule back.
static void test_a_rule_that_ends_during_a_save_stays_ended() {
  for (int what = 0; what < 5; what++) {
    Rig r;
    r.store.begin(true);
    expect(RuleStatus::kOk, addTimed(r, "short.example.com", 60));
    if (what == 4) expect(RuleStatus::kOk, addTimed(r, "long.example.com", 3600));
    bool ended = false;
    r.fs.onChange = [&] {
      TEST_ASSERT_FALSE(r.lock.held);
      if (ended) return;
      ended = true;
      r.clock.advanceSeconds(60);
      if (what) r.store.tickTimed();  // 0: no tick got through
    };
    switch (what) {
      case 0:
      case 1: expect(RuleStatus::kOk, r.store.add(false, rule("b.net"))); break;
      case 2: expect(RuleStatus::kOk, r.store.replace(true, listOf("other.net"))); break;
      case 3: expect(RuleStatus::kOk, addTimed(r, "long.example.com", 3600)); break;
      default: expect(RuleStatus::kOk, r.store.remove(true, rule("long.example.com")));
    }
    TEST_ASSERT_TRUE(ended);
    r.fs.onChange = nullptr;
    TEST_ASSERT_EQUAL_STRING("b", r.verdict("short.example.com"));
    TEST_ASSERT_EQUAL_STRING(what == 3 ? "a" : "b", r.verdict("long.example.com"));
    TEST_ASSERT_FALSE(r.store.problems().stale);
    r.store.saveTimedChanges();
    TEST_ASSERT_EQUAL(std::string::npos, r.file(kTimed).find("short"));
  }
}

// An edit is refused without memory. An end needs none: the rule stops on time.
static void test_a_timed_rule_ends_without_memory() {
  Rig r;
  r.put(kTimed, span("later.example.com", kUnix, kUnix + 3600));
  r.store.begin(true);
  r.store.tickTimed();
  expect(RuleStatus::kOk, addTimed(r, "ads.example.com", 60));
  const std::string saved = r.file(kTimed);
  HeapMemory::limit = HeapMemory::used;
  expect(RuleStatus::kNoMemory, addTimed(r, "b.example.com", 60));
  expect(RuleStatus::kNoMemory, r.store.remove(true, rule("ads.example.com")));
  expectText(saved, r.file(kTimed));
  TEST_ASSERT_EQUAL_STRING("a", r.verdict("ads.example.com"));

  r.clock.advanceSeconds(60);
  HeapMemory::allocs = 0;
  r.store.tickTimed();
  TEST_ASSERT_EQUAL(0, HeapMemory::allocs);
  TEST_ASSERT_FALSE(r.store.problems().stale);
  TEST_ASSERT_EQUAL_STRING("b", r.verdict("ads.example.com"));
  TEST_ASSERT_EQUAL_STRING("b", r.verdict("x.ads.example.com"));
  why(r, "ads.example.com");
  TEST_ASSERT_EQUAL_STRING("a", r.verdict("good.example.com"));
  TEST_ASSERT_EQUAL_STRING("a", r.verdict("later.example.com"));
}

// Only a restored rule that starts needs new sets. Until there is memory it stays blocked,
// that is said, and other rules end all the same.
static void test_a_timed_rule_that_cannot_start_yet() {
  Rig r;
  r.put(kTimed, span("ads.example.com", kUnix, kUnix + 3600));
  r.clock.setSynced(false);
  r.store.begin(true);
  expect(RuleStatus::kOk, addTimed(r, "short.example.com", 60));
  r.clock.setSynced(true);
  HeapMemory::limit = HeapMemory::used;
  for (int i = 0; i < 3; i++) r.store.tickTimed();
  TEST_ASSERT_TRUE(r.store.problems().stale);
  TEST_ASSERT_EQUAL(1, r.log.count(hal::LogLevel::kError, "out of memory"));
  TEST_ASSERT_EQUAL_STRING("b", r.verdict("ads.example.com"));
  why(r, "ads.example.com");
  TEST_ASSERT_EQUAL_STRING("a", r.verdict("short.example.com"));
  expect(RuleStatus::kNoMemory, r.store.reload());
  r.clock.advanceSeconds(60);
  r.store.tickTimed();
  TEST_ASSERT_EQUAL_STRING("b", r.verdict("short.example.com"));
  HeapMemory::reset();
  r.store.tickTimed();
  TEST_ASSERT_FALSE(r.store.problems().stale);
  TEST_ASSERT_EQUAL_STRING("a", r.verdict("ads.example.com"));
}

// Rules end and start during the save, and all memory goes: what was saved applies.
static void test_an_edit_applies_whatever_happens_during_its_save() {
  for (const bool tick : {false, true}) {
    Rig r;
    r.put(kTimed, span("starts.example.com", kUnix, kUnix + 3600));
    r.clock.setSynced(false);
    r.store.begin(true);
    expect(RuleStatus::kOk, addTimed(r, "short.example.com", 60));
    bool done = false;
    r.fs.onChange = [&] {
      if (done) return;
      done = true;
      r.clock.advanceSeconds(60);
      r.clock.setSynced(true);
      HeapMemory::limit = HeapMemory::used;
      if (tick) r.store.tickTimed();
    };
    expect(RuleStatus::kOk, r.store.add(false, rule("b.net")));
    HeapMemory::reset();
    TEST_ASSERT_TRUE(done);
    TEST_ASSERT_FALSE(r.store.problems().stale);
    TEST_ASSERT_EQUAL_STRING("b", r.verdict("b.net"));
    TEST_ASSERT_EQUAL_STRING("b", r.verdict("short.example.com"));
    TEST_ASSERT_EQUAL_STRING("a", r.verdict("starts.example.com"));
    TEST_ASSERT_EQUAL_STRING("a", r.verdict("good.example.com"));
  }
}

static void test_a_failed_save_of_a_timed_rule_changes_nothing() {
  Rig r;
  r.store.begin(true);
  expect(RuleStatus::kOk, addTimed(r, "ads.example.com", 60));
  r.fs.failOpenWrite = true;
  expect(RuleStatus::kNotSaved, addTimed(r, "b.example.com", 60));
  expect(RuleStatus::kNotSaved, r.store.remove(true, rule("ads.example.com")));
  TEST_ASSERT_EQUAL_STRING("b", r.verdict("b.example.com"));
  TEST_ASSERT_EQUAL_STRING("a", r.verdict("ads.example.com"));
  // The end doesn't wait for flash; the file follows, at most one attempt a minute.
  r.clock.advanceSeconds(60);
  r.store.tickTimed();
  TEST_ASSERT_EQUAL_STRING("b", r.verdict("ads.example.com"));
  r.store.saveTimedChanges();
  r.fs.failOpenWrite = false;
  r.store.saveTimedChanges();
  TEST_ASSERT_TRUE(r.file(kTimed).size() > 1);
  r.clock.advanceSeconds(60);
  r.store.saveTimedChanges();
  expectText("", r.file(kTimed));
}

// A start without the custom rules leaves the timed ones off too: they are allow rules.
static void expectAllOff(Rig& r) {
  expectNothingActive(r);
  TEST_ASSERT_EQUAL(0, timedCount(r));
  r.store.tickTimed();  // the supervisor runs all the time
  r.store.saveTimedChanges();
  TEST_ASSERT_EQUAL_STRING("-", r.verdict("ads.example.com"));
  why(r, "ads.example.com");
}

static void test_a_skipped_start_brings_timed_rules_back_with_the_lists() {
  for (int what = 0; what < 6; what++) {
    Rig r;
    r.put(kTimed, span("ads.example.com", kUnix - 100, kUnix + 500) +
                      span("over.example.com", kUnix - 100, kUnix + 200));
    const std::string saved = r.file(kTimed);
    r.store.begin(false);
    expectAllOff(r);
    expectText(saved, r.file(kTimed));
    r.clock.advanceSeconds(300);  // their time goes on
    switch (what) {
      case 0: expect(RuleStatus::kOk, r.store.reload()); break;
      case 1: expect(RuleStatus::kOk, r.store.add(false, rule("b.net"))); break;
      case 2: expect(RuleStatus::kOk, addTimed(r, "b.net", 60)); break;
      case 3: expect(RuleStatus::kNotFound, r.store.remove(true, rule("b.net"))); break;
      case 4: TEST_ASSERT_NOT_NULL(r.store.complete(false).get()); break;
      default: expect(RuleStatus::kOk, r.store.replace(true, listOf("good.example.com")));
    }
    expectProblems(false, false, false, r.store);
    TEST_ASSERT_EQUAL_STRING("b", r.verdict("example.com"));
    TEST_ASSERT_EQUAL_STRING("a", r.verdict("good.example.com"));
    TEST_ASSERT_EQUAL_STRING("a", r.verdict("ads.example.com"));
    TEST_ASSERT_EQUAL_UINT32(200, why(r, "ads.example.com").secondsLeft);
    TEST_ASSERT_EQUAL_STRING("b", r.verdict("over.example.com"));
    r.clock.advanceSeconds(200);
    r.store.tickTimed();
    TEST_ASSERT_EQUAL_STRING("b", r.verdict("ads.example.com"));
  }
}

static void test_removing_a_timed_rule_after_a_skipped_start() {
  Rig r;
  r.put(kTimed, span("ads.example.com", kUnix, kUnix + 500));
  r.store.begin(false);
  expect(RuleStatus::kOk, r.store.remove(true, rule("ads.example.com")));
  TEST_ASSERT_EQUAL_STRING("b", r.verdict("ads.example.com"));
  TEST_ASSERT_EQUAL_STRING("a", r.verdict("good.example.com"));
  expectText("", r.file(kTimed));

  Rig only;  // timed rules are a reason to say "off", also without any list
  only.fs.remove(kBlock);
  only.fs.remove(kAllow);
  only.put(kTimed, span("ads.example.com", kUnix, kUnix + 500));
  only.store.begin(false);
  expectAllOff(only);
}

static void test_no_memory_after_a_skipped_start_keeps_timed_rules_off_too() {
  int refused = 0;
  for (size_t room = 0;; room += 50) {
    Rig r;
    r.put(kTimed, span("ads.example.com", kUnix, kUnix + 500));
    const std::string saved = r.file(kTimed);
    r.store.begin(false);
    HeapMemory::limit = HeapMemory::used + room;
    const RuleStatus st = r.store.reload();
    if (st == RuleStatus::kOk) {
      TEST_ASSERT_EQUAL_STRING("a", r.verdict("ads.example.com"));
      break;
    }
    refused++;
    expect(RuleStatus::kNoMemory, st);
    expect(RuleStatus::kNoMemory, addTimed(r, "b.net", 60));
    HeapMemory::reset();
    expectAllOff(r);
    expectText(saved, r.file(kTimed));
    expect(RuleStatus::kOk, r.store.reload());
    TEST_ASSERT_EQUAL_STRING("a", r.verdict("ads.example.com"));
  }
  TEST_ASSERT_GREATER_THAN(20, refused);
}

static void test_a_damaged_timed_file() {
  for (const bool skipped : {false, true}) {
    Rig r;
    r.put(kTimed, span("ads.example.com", kUnix, kUnix + 500) + span("lost.example.com", kUnix, kUnix + 500));
    const std::string saved = r.file(kTimed);
    r.fs.shortReadPath = kTimed;
    r.fs.shortReadAt = saved.size() - 4;
    r.store.begin(!skipped);
    if (skipped) expect(RuleStatus::kTimedNotLoaded, r.store.reload());
    TEST_ASSERT_TRUE(r.store.problems().timedIncomplete);
    TEST_ASSERT_FALSE(r.store.problems().skipped);
    TEST_ASSERT_EQUAL_STRING("a", r.verdict("ads.example.com"));  // the whole lines apply
    TEST_ASSERT_EQUAL_STRING("b", r.verdict("lost.example.com"));
    expect(RuleStatus::kTimedNotLoaded, addTimed(r, "b.net", 60));
    expect(RuleStatus::kTimedNotLoaded, r.store.remove(true, rule("ads.example.com")));
    expect(RuleStatus::kTimedNotLoaded, r.store.remove(true, rule("b.net")));  // it may be in there
    expect(RuleStatus::kOk, r.store.remove(true, rule("good.example.com")));
    expect(RuleStatus::kOk, r.store.add(true, rule("b.net")));  // the lists work
    r.clock.advanceSeconds(500);                                // and an end doesn't need the file
    r.store.tickTimed();
    TEST_ASSERT_EQUAL_STRING("b", r.verdict("ads.example.com"));
    r.store.saveTimedChanges();
    expectText(saved, r.file(kTimed));
    r.fs.shortReadPath.clear();
    expect(RuleStatus::kOk, r.store.reload());
    TEST_ASSERT_FALSE(r.store.problems().any());
  }
}

// The part that a damaged start did read applies already. Reading the whole file must not
// lose track of it, wherever memory runs out: it would never end.
static void test_no_memory_while_reading_timed_rules_again() {
  int refused = 0;
  for (size_t room = 0;; room += 50) {
    Rig r;
    const std::string first = span("ads.example.com", kUnix, kUnix + 500);
    r.put(kTimed, first + span("more.example.com", kUnix, kUnix + 500));
    r.fs.shortReadPath = kTimed;
    r.fs.shortReadAt = first.size() + 5;
    r.store.begin(true);
    TEST_ASSERT_EQUAL_STRING("a", r.verdict("ads.example.com"));
    r.fs.shortReadPath.clear();
    const std::string saved = r.file(kTimed);
    HeapMemory::limit = HeapMemory::used + room;
    const RuleStatus st = r.store.reload();
    HeapMemory::reset();
    TEST_ASSERT_FALSE(r.store.problems().stale);
    TEST_ASSERT_EQUAL(st != RuleStatus::kOk, r.store.problems().timedIncomplete);
    TEST_ASSERT_EQUAL_STRING("a", r.verdict("ads.example.com"));
    TEST_ASSERT_EQUAL_STRING(st == RuleStatus::kOk ? "a" : "b", r.verdict("more.example.com"));
    expectText(saved, r.file(kTimed));
    r.clock.advanceSeconds(500);
    r.store.tickTimed();
    TEST_ASSERT_EQUAL_STRING("b", r.verdict("ads.example.com"));
    TEST_ASSERT_EQUAL_STRING("b", r.verdict("more.example.com"));
    if (st == RuleStatus::kOk) break;
    expect(RuleStatus::kNoMemory, st);
    refused++;
  }
  TEST_ASSERT_GREATER_THAN(20, refused);
}

// Nothing mounted: an export must not take the lists for empty, and an import can't replace them.
static void test_without_a_file_system_the_rules_count_as_not_loaded() {
  Rig r;
  r.put("/custom.txt", "ads.example.com\n");
  r.fs.unmounted = true;
  r.store.begin(true);
  for (const bool allow : {false, true}) {
    RuleStatus why = RuleStatus::kOk;
    TEST_ASSERT_NULL(r.store.complete(allow, &why).get());
    expect(RuleStatus::kNotLoaded, why);
    expect(RuleStatus::kNotSaved, r.store.replace(allow, listOf("new.net")));
    TEST_ASSERT_NULL(r.store.complete(allow, &why).get());
  }
  r.fs.unmounted = false;
  expectText("ads.example.com\n", r.file("/custom.txt"));
}

// A timed file that is damaged for good: "Try again" gives up on what can't be read, but
// only after a second failure of the file itself, and nothing else does.
static void test_trying_again_gives_up_on_a_damaged_timed_file() {
  for (const bool openFails : {false, true}) {
    Rig r;
    const std::string first = span("ads.example.com", kUnix, kUnix + 500);
    const std::string saved = first + span("lost.example.com", kUnix, kUnix + 500);
    r.put(kTimed, saved);
    if (openFails) r.fs.failReadPath = kTimed;
    r.fs.shortReadPath = kTimed;
    r.fs.shortReadAt = first.size() + 5;
    r.store.begin(true);
    expect(RuleStatus::kTimedNotLoaded, addTimed(r, "b.net", 60));
    bool gaveUp = true;
    HeapMemory::limit = HeapMemory::used;  // says nothing about the file
    expect(RuleStatus::kNoMemory, r.store.reload(&gaveUp));
    TEST_ASSERT_FALSE(gaveUp);
    HeapMemory::reset();
    r.fs.failOpenWrite = true;
    expect(RuleStatus::kNotSaved, r.store.reload(&gaveUp));
    TEST_ASSERT_FALSE(gaveUp);
    expectText(saved, r.file(kTimed));
    TEST_ASSERT_TRUE(r.store.problems().timedIncomplete);
    r.fs.failOpenWrite = false;

    expect(RuleStatus::kOk, r.store.reload(&gaveUp));
    TEST_ASSERT_TRUE(gaveUp);
    TEST_ASSERT_FALSE(r.store.problems().any());
    TEST_ASSERT_EQUAL(1, r.log.count(hal::LogLevel::kWarn, "removed"));
    expectText(openFails ? "" : first, r.file(kTimed));  // what was read stays
    TEST_ASSERT_EQUAL_STRING(openFails ? "b" : "a", r.verdict("ads.example.com"));
    r.fs.shortReadPath.clear();
    r.fs.failReadPath.clear();
    expect(RuleStatus::kOk, addTimed(r, "b.net", 60));
    TEST_ASSERT_EQUAL_STRING("a", r.verdict("b.net"));
    expect(RuleStatus::kOk, r.store.reload(&gaveUp));
    TEST_ASSERT_FALSE(gaveUp);
  }
}

// The two reads can fail at different places: the longer one counts.
static void test_giving_up_keeps_what_the_better_read_gave() {
  const std::string first = span("ads.example.com", kUnix, kUnix + 500);
  const std::string saved = first + span("lost.example.com", kUnix, kUnix + 500);
  for (const bool secondIsBetter : {true, false}) {
    Rig r;
    r.put(kTimed, saved);
    r.fs.shortReadPath = kTimed;
    r.fs.shortReadAt = secondIsBetter ? 5 : first.size() + 5;
    r.store.begin(true);
    r.fs.shortReadAt = secondIsBetter ? first.size() + 5 : 5;
    // Without permission to give up: what could be read applies, the file stays.
    expect(RuleStatus::kTimedNotLoaded, r.store.reload());
    TEST_ASSERT_EQUAL_STRING("a", r.verdict("ads.example.com"));
    expectText(saved, r.file(kTimed));
    TEST_ASSERT_TRUE(r.store.problems().timedIncomplete);
    bool gaveUp = false;
    expect(RuleStatus::kOk, r.store.reload(&gaveUp));
    TEST_ASSERT_TRUE(gaveUp);
    expectText(first, r.file(kTimed));
    TEST_ASSERT_EQUAL_STRING("a", r.verdict("ads.example.com"));
  }
  // Both at once: nothing at the start, a part at "Try again".
  Rig r;
  r.put(kTimed, saved);
  r.fs.failReadPath = kTimed;
  r.store.begin(true);
  r.fs.failReadPath.clear();
  r.fs.shortReadPath = kTimed;
  r.fs.shortReadAt = first.size() + 5;
  bool gaveUp = false;
  expect(RuleStatus::kOk, r.store.reload(&gaveUp));
  TEST_ASSERT_TRUE(gaveUp);
  expectText(first, r.file(kTimed));
  TEST_ASSERT_EQUAL_STRING("a", r.verdict("ads.example.com"));
}

static void test_trying_again_never_gives_up_on_a_list() {
  Rig r;
  r.put(kAllow, "good.example.com\nlost.example.com\n");
  const std::string saved = r.file(kAllow);
  r.fs.shortReadPath = kAllow;
  r.fs.shortReadAt = 20;
  r.store.begin(true);
  bool gaveUp = true;
  for (int i = 0; i < 3; i++) expect(RuleStatus::kNotLoaded, r.store.reload(&gaveUp));
  TEST_ASSERT_FALSE(gaveUp);
  expectText(saved, r.file(kAllow));
}

// ---- an import of both lists ----

struct Both {
  RuleStatus block, allow;
};
static Both replaceBoth(Rig& r, const char* block, const char* allow) {
  const RuleListPtr b = listOf(block), a = listOf(allow);
  Both st;
  r.store.replaceBoth(b, a, st.block, st.allow);
  return st;
}

static std::string longRules(int n) {
  std::string text;
  for (int i = 0; i < n; i++) text += std::string(60, 'x') + std::to_string(i) + ".example.com\n";
  return text;
}

// The old lists never fit in memory here, so no start and no other edit gets past them.
static void test_an_import_of_both_lists_needs_no_room_for_the_old_ones() {
  Rig r;
  r.put(kBlock, longRules(800));
  r.put(kAllow, longRules(800));
  r.put(kTimed, span("ads.example.com", kUnix, kUnix + 500));
  HeapMemory::limit = 40000;
  r.store.begin(true);
  expectNothingActive(r);
  expect(RuleStatus::kNoMemory, r.store.reload());
  expect(RuleStatus::kNoMemory, r.store.replace(false, listOf("example.com")));
  const Both st = replaceBoth(r, "example.com", "good.example.com");
  expect(RuleStatus::kOk, st.block);
  expect(RuleStatus::kOk, st.allow);
  expectText(kBlockText, r.file(kBlock));
  expectText(kAllowText, r.file(kAllow));
  expectProblems(false, false, false, r.store);
  TEST_ASSERT_EQUAL_STRING("b", r.verdict("example.com"));
  TEST_ASSERT_EQUAL_STRING("a", r.verdict("good.example.com"));
  TEST_ASSERT_EQUAL_STRING("a", r.verdict("ads.example.com"));  // timed rules are not in the file
}

// Without the memory nothing is written: at every point both lists are the old or the new.
static void test_an_import_of_both_lists_without_memory_changes_nothing() {
  for (const bool started : {false, true}) {
    int refused = 0;
    for (size_t room = 0;; room += 20) {
      Rig r;
      r.put(kTimed, span("while.example.com", kUnix, kUnix + 500));
      r.store.begin(started);
      if (started) r.store.tickTimed();
      const RuleListPtr b = listOf("new.net"), a = listOf("new.org");
      HeapMemory::limit = HeapMemory::used + room;
      Both st;
      r.store.replaceBoth(b, a, st.block, st.allow);
      HeapMemory::reset();
      if (st.block == RuleStatus::kOk && st.allow == RuleStatus::kOk) {
        TEST_ASSERT_EQUAL_STRING("b", r.verdict("new.net"));
        TEST_ASSERT_EQUAL_STRING("-", r.verdict("example.com"));
        TEST_ASSERT_EQUAL_STRING("a", r.verdict("while.example.com"));
        break;
      }
      refused++;
      expect(RuleStatus::kNoMemory, st.block);
      expect(RuleStatus::kNoMemory, st.allow);
      expectText(kBlockText, r.file(kBlock));
      expectText(kAllowText, r.file(kAllow));
      expect(RuleStatus::kOk, r.store.reload());
      expectBothActive(r);
      TEST_ASSERT_EQUAL_STRING("a", r.verdict("while.example.com"));
    }
    TEST_ASSERT_GREATER_THAN(5, refused);
  }
}

// Flash fails at the first or the second list. What isn't replaced is still there, and what
// is on flash applies, or all of it is off.
static void test_an_import_of_both_lists_that_fails_halfway_loses_nothing() {
  for (const bool started : {false, true}) {
    for (const bool secondFails : {false, true}) {
      Rig r;
      r.store.begin(started);
      r.fs.failRenameFrom = {secondFails ? "/allow.txt.new" : "/custom.txt.new"};
      r.fs.onChange = [&] { TEST_ASSERT_FALSE(r.lock.held); };
      const Both st = replaceBoth(r, "new.net", "new.org");
      expect(secondFails ? RuleStatus::kOk : RuleStatus::kNotSaved, st.block);
      expect(RuleStatus::kNotSaved, st.allow);  // not even tried after a failure
      expectProblems(false, false, false, r.store);
      expectText(secondFails ? "new.net\n" : kBlockText, r.file(kBlock));
      expectText(kAllowText, r.file(kAllow));
      expectText(r.file(kBlock), r.list(false));
      expectText(r.file(kAllow), r.list(true));
      TEST_ASSERT_EQUAL_STRING(secondFails ? "b" : "-", r.verdict("new.net"));
    }
  }
  // The same, but the old allow rules don't fit: off, and still on flash.
  Rig r;
  const std::string old = longRules(800);
  r.put(kAllow, old);
  HeapMemory::limit = 40000;
  r.store.begin(false);
  r.fs.failRenameFrom = {"/allow.txt.new"};
  const Both st = replaceBoth(r, "new.net", "new.org");
  expect(RuleStatus::kOk, st.block);
  expect(RuleStatus::kNotSaved, st.allow);
  expectNothingActive(r);
  expectText(old, r.file(kAllow));
}

static void test_an_import_of_both_lists_over_damaged_ones() {
  Rig r;
  r.fs.failReadPath = kBlock;
  r.store.begin(true);
  expectProblems(false, true, false, r.store);
  const Both st = replaceBoth(r, "new.net", "new.org");
  expect(RuleStatus::kOk, st.block);
  expect(RuleStatus::kOk, st.allow);
  expectProblems(false, false, false, r.store);
}

static void test_why_a_list_is_not_complete() {
  Rig r;
  r.store.begin(false);
  RuleStatus why = RuleStatus::kOk;
  HeapMemory::limit = HeapMemory::used;
  TEST_ASSERT_NULL(r.store.complete(false, &why).get());
  expect(RuleStatus::kNoMemory, why);
  HeapMemory::reset();
  r.fs.failReadPath = kBlock;
  TEST_ASSERT_NULL(r.store.complete(false, &why).get());
  expect(RuleStatus::kNotLoaded, why);
  TEST_ASSERT_NOT_NULL(r.store.complete(true, &why).get());
  expect(RuleStatus::kOk, why);
}

// Time goes on between two readings of the clock.
struct StepClock final : hal::IClock {
  mutable uint64_t ms = 1000000;
  uint64_t monotonicMs() const override { return ms++; }
  bool wallClockSynced() const override { return true; }
  int64_t unixTime() const override { return kUnix + static_cast<int64_t>(ms / 1000); }
  util::CivilTime localTimeAt(int64_t) const override { return {}; }
};

static void test_a_rule_that_ends_between_two_clock_readings() {
  for (uint64_t before = 0; before < 40; before++) {
    Rig r;
    StepClock clock;
    RuleStore store(r.fs, {}, HeapMemory::get(), r.matcher, r.lock, r.log, clock);
    store.begin(true);
    bool thisRunOnly;
    expect(RuleStatus::kOk, store.addTimed(rule("short.example.com"), 60, thisRunOnly));
    TEST_ASSERT_EQUAL_STRING("a", r.verdict("short.example.com"));
    clock.ms += 60000 - before;
    expect(RuleStatus::kOk, store.addTimed(rule("long.example.com"), 3600, thisRunOnly));
    clock.ms += 100;
    store.tickTimed();
    TEST_ASSERT_EQUAL_STRING("b", r.verdict("short.example.com"));
    TEST_ASSERT_EQUAL_STRING("a", r.verdict("long.example.com"));
  }
}

static void test_a_restored_rule_waits_for_the_clock() {
  Rig r;
  r.put(kTimed, span("ads.example.com", kUnix, kUnix + 86400));
  r.clock.setSynced(false);
  r.store.begin(true);
  r.store.tickTimed();
  TEST_ASSERT_EQUAL_STRING("b", r.verdict("ads.example.com"));
  TEST_ASSERT_EQUAL(1, timedCount(r));
  r.clock.setSynced(true);  // to a time that is too early
  r.clock.setUnix(kUnix + 3600);
  r.store.tickTimed();
  TEST_ASSERT_EQUAL_STRING("a", r.verdict("ads.example.com"));
  // Corrected while an edit is written: the edit must not publish it again.
  bool done = false;
  r.fs.onChange = [&] {
    if (done) return;
    done = true;
    r.clock.setUnix(kUnix + 86400);
  };
  expect(RuleStatus::kOk, r.store.add(false, rule("b.net")));
  TEST_ASSERT_EQUAL_STRING("b", r.verdict("ads.example.com"));
}

static std::string json(const RuleListPtr& block, const RuleListPtr& allow, size_t piece,
                        const std::vector<rules::TimedAllowView>& timed = {}) {
  util::Block<rules::TimedAllowView> views(HeapMemory::get());
  for (const auto& v : timed) TEST_ASSERT_TRUE(views.push(v));
  rules::RulesJson j(block, allow, std::move(views));
  const size_t size = j.size();
  std::string out;
  char buf[64];
  size_t n;
  while ((n = j.read(buf, piece)) > 0) {
    TEST_ASSERT_LESS_OR_EQUAL(piece, n);
    out.append(buf, n);
  }
  TEST_ASSERT_EQUAL(size, out.size());  // it is the Content-Length
  return out;
}

static void test_rules_json_in_pieces_of_any_size() {
  auto two = std::make_shared<rules::RuleList>(HeapMemory::get());
  two->add(rule("a.com"));
  two->add(rule("b.org"));
  const RuleListPtr one = listOf("c.net"), none = std::make_shared<rules::RuleList>(HeapMemory::get());
  for (const size_t piece : {1, 2, 3, 7, 64}) {
    expectText("{\"block\":[\"a.com\",\"b.org\"],\"allow\":[\"c.net\"],\"allowUntil\":[]}",
               json(two, one, piece));
    expectText("{\"block\":[],\"allow\":[\"a.com\",\"b.org\"],\"allowUntil\":[]}", json(none, two, piece));
    expectText("{\"block\":[],\"allow\":[],\"allowUntil\":[]}", json(none, none, piece));
  }
}

static void test_rules_json_with_timed_rules() {
  const RuleListPtr one = listOf("c.net"), none = std::make_shared<rules::RuleList>(HeapMemory::get());
  std::vector<rules::TimedAllowView> v(2);
  strcpy(v[0].domain, "a.com");
  v[0].secondsLeft = 86400;
  memset(v[1].domain, 'x', rules::kMaxRuleDomain);
  v[1].pending = true;
  for (const size_t piece : {1, 5, 64})
    expectText(
        "{\"block\":[],\"allow\":[\"c.net\"],\"allowUntil\":[{\"d\":\"a.com\",\"s\":86400,\"wait\":false},"
        "{\"d\":\"" +
            std::string(rules::kMaxRuleDomain, 'x') + "\",\"s\":0,\"wait\":true}]}",
        json(none, one, piece, v));
}

static void test_rules_json_needs_no_memory() {
  const RuleListPtr one = listOf("c.net");
  HeapMemory::limit = HeapMemory::used;
  HeapMemory::allocs = 0;
  json(one, one, 5);
  TEST_ASSERT_EQUAL(0, HeapMemory::allocs);
}

static void test_what_an_allow_rule_goes_over() {
  const auto over = [](const char* own, const char* name) {
    rules::RuleList l(HeapMemory::get());
    TEST_ASSERT_TRUE(l.add({"first.example", 13}) && l.add({own, strlen(own)}));
    rules::Rule which;
    return rules::goesOver(l, name, which) && which.len == strlen(own);
  };
  TEST_ASSERT_TRUE(over("shop.example", "shop.example"));
  TEST_ASSERT_TRUE(over("shop.example", "a.b.shop.example"));
  TEST_ASSERT_TRUE(over("a.b.shop.example", "shop.example"));
  TEST_ASSERT_FALSE(over("shop.example", "workshop.example"));
  TEST_ASSERT_FALSE(over("workshop.example", "shop.example"));
  TEST_ASSERT_FALSE(over("shop.example.org", "shop.example"));
  TEST_ASSERT_FALSE(over("p.example", "shop.example"));
}

// The owner allows a name on the dashboard while their own rules are off, or not all known.
static void test_the_owner_hears_what_an_allow_rule_goes_over() {
  const auto allow = [](Rig& r, const char* name) {
    const rules::RuleProblems before = r.store.problems();
    TEST_ASSERT_TRUE(r.store.add(true, {name, strlen(name)}) == RuleStatus::kOk);
    char text[rules::kMaxRuleDomain + 100];
    rules::warnGoesOver(before, r.store.problems(), *r.store.list(false), name, text, sizeof(text));
    return std::string(text);
  };
  {
    Rig r;
    r.store.begin(false);
    TEST_ASSERT_TRUE(r.store.problems().skipped);
    TEST_ASSERT_EQUAL_STRING(
        "your own block rule example.com was off after a failed start, and this goes over it",
        allow(r, "shop.example.com").c_str());
    TEST_ASSERT_EQUAL_STRING("", allow(r, "www.example.com").c_str());  // now the owner can see the rule
  }
  {
    Rig r;
    r.store.begin(false);
    TEST_ASSERT_EQUAL_STRING("", allow(r, "other.example").c_str());
  }
  {
    Rig r;
    r.store.begin(true);
    TEST_ASSERT_EQUAL_STRING("", allow(r, "example.com").c_str());
  }
  char text[200];
  rules::RuleProblems damaged;
  damaged.blockIncomplete = true;
  rules::warnGoesOver(damaged, damaged, rules::RuleList(HeapMemory::get()), "*.Shop.example", text,
                      sizeof(text));
  TEST_ASSERT_EQUAL_STRING("some of your own block rules can't be read, and this may go over one of them",
                           text);
  {
    Rig r;
    r.put(kBlock, "ads*.example\n");
    r.store.begin(false);
    TEST_ASSERT_EQUAL_STRING(
        "your own block rule ads*.example was off after a failed start, and this goes over it",
        allow(r, "ads1.example").c_str());
  }
  {
    Rig r;
    r.put(kBlock, "ads1.example\n");
    r.store.begin(false);
    TEST_ASSERT_EQUAL_STRING(
        "your own block rule ads1.example was off after a failed start, and this goes over it",
        allow(r, "ads*").c_str());
  }
}

int main(int, char**) {
  UNITY_BEGIN();
  RUN_TEST(test_normal_start_and_edits);
  RUN_TEST(test_a_failed_save_changes_nothing);
  RUN_TEST(test_no_memory_for_an_edit_changes_nothing);
  RUN_TEST(test_a_skipped_start_uses_no_rule_and_says_so);
  RUN_TEST(test_the_first_use_after_a_skipped_start_loads_both_lists);
  RUN_TEST(test_an_import_of_one_list_after_a_skipped_start_brings_back_the_other);
  RUN_TEST(test_no_memory_after_a_skipped_start_keeps_both_lists_off);
  RUN_TEST(test_a_damaged_other_list_after_a_skipped_start_is_shown);
  RUN_TEST(test_a_damaged_list_at_a_normal_start);
  RUN_TEST(test_no_memory_while_reading_again_never_loses_a_rule);
  RUN_TEST(test_patterns_live_in_the_same_files);
  RUN_TEST(test_timed_rules_apply_and_end);
  RUN_TEST(test_a_permanent_allow_rule_wins_over_a_timed_one);
  RUN_TEST(test_a_rule_that_ends_during_a_save_stays_ended);
  RUN_TEST(test_a_timed_rule_ends_without_memory);
  RUN_TEST(test_a_timed_rule_that_cannot_start_yet);
  RUN_TEST(test_an_edit_applies_whatever_happens_during_its_save);
  RUN_TEST(test_a_failed_save_of_a_timed_rule_changes_nothing);
  RUN_TEST(test_a_skipped_start_brings_timed_rules_back_with_the_lists);
  RUN_TEST(test_removing_a_timed_rule_after_a_skipped_start);
  RUN_TEST(test_no_memory_after_a_skipped_start_keeps_timed_rules_off_too);
  RUN_TEST(test_a_damaged_timed_file);
  RUN_TEST(test_no_memory_while_reading_timed_rules_again);
  RUN_TEST(test_without_a_file_system_the_rules_count_as_not_loaded);
  RUN_TEST(test_trying_again_gives_up_on_a_damaged_timed_file);
  RUN_TEST(test_giving_up_keeps_what_the_better_read_gave);
  RUN_TEST(test_trying_again_never_gives_up_on_a_list);
  RUN_TEST(test_an_import_of_both_lists_needs_no_room_for_the_old_ones);
  RUN_TEST(test_an_import_of_both_lists_without_memory_changes_nothing);
  RUN_TEST(test_an_import_of_both_lists_that_fails_halfway_loses_nothing);
  RUN_TEST(test_an_import_of_both_lists_over_damaged_ones);
  RUN_TEST(test_why_a_list_is_not_complete);
  RUN_TEST(test_a_rule_that_ends_between_two_clock_readings);
  RUN_TEST(test_a_restored_rule_waits_for_the_clock);
  RUN_TEST(test_rules_json_in_pieces_of_any_size);
  RUN_TEST(test_rules_json_with_timed_rules);
  RUN_TEST(test_rules_json_needs_no_memory);
  RUN_TEST(test_what_an_allow_rule_goes_over);
  RUN_TEST(test_the_owner_hears_what_an_allow_rule_goes_over);
  return UNITY_END();
}
