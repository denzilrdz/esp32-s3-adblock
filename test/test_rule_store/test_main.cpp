// Tests for lib/core/rules/rule_store: the two custom rule lists with their files and what
// lookups use, also after a start that left them on flash. And rules/rules_json.

#include <unity.h>

#include <cstring>
#include <memory>
#include <string>

#include "blocklist/index.h"
#include "blocklist/matcher.h"
#include "fakes/capturing_logger.h"
#include "fakes/heap_memory.h"
#include "fakes/mem_file_system.h"
#include "rules/rule_store.h"
#include "rules/rules_json.h"

using rules::RuleListPtr;
using rules::RuleStatus;
using rules::RuleStore;

static constexpr const char* kBlock = "/custom.txt";
static constexpr const char* kAllow = "/allow.txt";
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
  RuleStore store{fs, {}, HeapMemory::get(), matcher, lock, log};

  Rig() {
    put(kBlock, kBlockText);
    put(kAllow, kAllowText);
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

static std::string json(const RuleListPtr& block, const RuleListPtr& allow, size_t piece) {
  rules::RulesJson j(block, allow);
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
    expectText("{\"block\":[\"a.com\",\"b.org\"],\"allow\":[\"c.net\"]}", json(two, one, piece));
    expectText("{\"block\":[],\"allow\":[\"a.com\",\"b.org\"]}", json(none, two, piece));
    expectText("{\"block\":[],\"allow\":[]}", json(none, none, piece));
  }
}

static void test_rules_json_needs_no_memory() {
  const RuleListPtr one = listOf("c.net");
  HeapMemory::limit = HeapMemory::used;
  HeapMemory::allocs = 0;
  json(one, one, 5);
  TEST_ASSERT_EQUAL(0, HeapMemory::allocs);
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
  RUN_TEST(test_rules_json_in_pieces_of_any_size);
  RUN_TEST(test_rules_json_needs_no_memory);
  return UNITY_END();
}
