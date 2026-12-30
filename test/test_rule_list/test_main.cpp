// Tests for lib/core/util/block and lib/core/rules/rule_list: the custom rules as one block
// of text per list, edits that make a new block, running out of memory at every point.

#include <unity.h>

#include <algorithm>
#include <string>
#include <vector>

#include "fakes/heap_memory.h"
#include "fakes/mem_file_system.h"
#include "rules/rule_list.h"
#include "util/safe_file.h"

using rules::RuleList;
using rules::RuleListPtr;
using rules::RuleStatus;

constexpr size_t kMax = 1000;

void setUp() {
  HeapMemory::reset();
}
void tearDown() {
  HeapMemory::reset();
  TEST_ASSERT_EQUAL(0, HeapMemory::used);  // nothing leaks
}

static rules::Rule rule(const std::string& s) {
  return {s.data(), s.size()};
}

static RuleList listOf(const std::vector<std::string>& names) {
  RuleList l(HeapMemory::get());
  for (const std::string& n : names) TEST_ASSERT_TRUE(l.add(rule(n)));
  return l;
}

static std::string textOf(const RuleList& l) {
  return std::string(l.text() ? l.text() : "", l.bytes());
}

static void expectText(const std::string& want, const RuleList& l) {
  TEST_ASSERT_EQUAL_STRING(want.c_str(), textOf(l).c_str());
}

static void expectStatus(RuleStatus want, RuleStatus got) {
  TEST_ASSERT_EQUAL(static_cast<int>(want), static_cast<int>(got));
}

// The i-th of many different names of 253 characters that differ only at the end.
static std::string longName(size_t i) {
  std::string n = std::to_string(i) + ".example.com";
  n.insert(0, 253 - n.size(), 'a');
  for (size_t at = 60; at < 230; at += 60) n[at] = '.';
  return n;
}

static RuleList fullList() {
  RuleList l(HeapMemory::get());
  for (size_t i = 0; i < kMax; i++) TEST_ASSERT_TRUE(l.add(rule(longName(i))));
  return l;
}

// ---- block ----

static void test_block_grows_and_fails_without_losing_anything() {
  util::TextBlock b(HeapMemory::get());
  TEST_ASSERT_TRUE(b.append("abc", 3));
  TEST_ASSERT_TRUE(b.ok());
  HeapMemory::limit = HeapMemory::used;
  std::string big(10000, 'x');
  TEST_ASSERT_FALSE(b.append(big.data(), big.size()));
  TEST_ASSERT_FALSE(b.ok());
  TEST_ASSERT_EQUAL_STRING("abc", str(b).c_str());
  HeapMemory::limit = SIZE_MAX;
  TEST_ASSERT_FALSE(b.append("d", 1));  // sticky: a gap must not go unnoticed
  TEST_ASSERT_EQUAL_STRING("abc", str(b).c_str());
}

static void test_block_takes_the_exact_size_if_double_does_not_fit() {
  util::TextBlock b(HeapMemory::get());
  const std::string part(4096, 'x');
  TEST_ASSERT_TRUE(b.reserve(4096));
  TEST_ASSERT_TRUE(b.append(part.data(), part.size()));
  HeapMemory::limit = 4096 + 4196;  // old + new block while it moves
  TEST_ASSERT_TRUE(b.append(part.data(), 100));
  TEST_ASSERT_EQUAL(4196, b.size());
}

static void test_block_moves() {
  util::TextBlock a(HeapMemory::get());
  a.append("abc", 3);
  util::TextBlock b(std::move(a));
  TEST_ASSERT_EQUAL(0, a.size());
  a = std::move(b);
  TEST_ASSERT_EQUAL_STRING("abc", str(a).c_str());
}

static void test_a_block_without_memory_stays_empty() {
  util::TextBlock b;
  TEST_ASSERT_TRUE(b.append("", 0));
  TEST_ASSERT_FALSE(b.append("a", 1));
  TEST_ASSERT_EQUAL(0, b.size());
}

// ---- list ----

static void test_text_is_the_file_format() {
  const RuleList l = listOf({"a.com", "bb.example.org"});
  expectText("a.com\nbb.example.org\n", l);
  TEST_ASSERT_EQUAL(2, l.count());
  std::vector<std::string> seen;
  for (const rules::Rule r : l) seen.emplace_back(r.text, r.len);
  TEST_ASSERT_TRUE((seen == std::vector<std::string>{"a.com", "bb.example.org"}));
  const RuleList none(HeapMemory::get());
  for (const rules::Rule r : none) TEST_FAIL_MESSAGE(r.text);
}

static void test_a_rule_that_only_half_fits_is_left_out() {
  RuleList l(HeapMemory::get());
  TEST_ASSERT_TRUE(l.reserve(8));
  TEST_ASSERT_TRUE(l.add(rule("a.com")));
  HeapMemory::limit = HeapMemory::used;
  TEST_ASSERT_FALSE(l.add(rule("bb")));  // room for the name, not for its newline
  expectText("a.com\n", l);
  TEST_ASSERT_EQUAL(1, l.count());
}

static void test_edits_make_a_new_list() {
  const RuleList list = listOf({"a.com", "b.com"});
  RuleListPtr next;
  expectStatus(RuleStatus::kOk, rules::withRule(list, rule("c.com"), 3, next));
  expectText("a.com\nb.com\nc.com\n", *next);
  TEST_ASSERT_EQUAL(3, next->count());
  expectText("a.com\nb.com\n", list);  // a failed save has nothing to undo

  const RuleListPtr three = next;
  for (const char* gone : {"a.com", "b.com", "c.com"}) {
    expectStatus(RuleStatus::kOk, rules::withoutRule(*three, rule(gone), next));
    TEST_ASSERT_EQUAL(2, next->count());
    TEST_ASSERT_EQUAL(std::string::npos, textOf(*next).find(gone));
    TEST_ASSERT_EQUAL(12, next->bytes());
  }
  const RuleList one = listOf({"a.com"});
  expectStatus(RuleStatus::kOk, rules::withoutRule(one, rule("a.com"), next));
  TEST_ASSERT_EQUAL(0, next->count());
  expectText("", *next);
}

static void test_edits_that_change_nothing() {
  const RuleList list = listOf({"a.com", "b.com"});
  RuleListPtr next;
  expectStatus(RuleStatus::kOk, rules::withRule(list, rule("a.com"), 2, next));  // even when full
  TEST_ASSERT_NULL(next.get());
  expectStatus(RuleStatus::kListFull, rules::withRule(list, rule("c.com"), 2, next));
  TEST_ASSERT_NULL(next.get());
  expectStatus(RuleStatus::kNotFound, rules::withoutRule(list, rule("c.com"), next));
  TEST_ASSERT_NULL(next.get());
}

static void test_only_whole_names_match() {
  const RuleList list = listOf({"ads.example.com", "x.com"});
  RuleListPtr next;
  for (const char* part : {"example.com", "ads.example", "ads", "com", "x.co"})
    expectStatus(RuleStatus::kNotFound, rules::withoutRule(list, rule(part), next));
}

static void test_a_full_list_of_the_longest_names() {
  const RuleList list = fullList();
  TEST_ASSERT_EQUAL(kMax, list.count());
  TEST_ASSERT_EQUAL(kMax * 254, list.bytes());
  RuleListPtr next;
  expectStatus(RuleStatus::kListFull, rules::withRule(list, rule("one-more.com"), kMax, next));
  HeapMemory::reset();
  const size_t usedBefore = HeapMemory::used;
  expectStatus(RuleStatus::kOk, rules::withoutRule(list, rule(longName(999)), next));
  TEST_ASSERT_EQUAL((kMax - 1) * 254, next->bytes());
  TEST_ASSERT_EQUAL(1, HeapMemory::allocs);  // one block, of the right size
  TEST_ASSERT_EQUAL(next->bytes(), HeapMemory::used - usedBefore);
  RuleListPtr back;
  expectStatus(RuleStatus::kOk, rules::withRule(*next, rule(longName(999)), kMax, back));
  expectText(textOf(list), *back);
}

static void test_edits_without_memory_change_nothing() {
  const RuleList list = fullList();
  const std::string before = textOf(list);
  HeapMemory::limit = HeapMemory::used + 1000;
  RuleListPtr next;
  expectStatus(RuleStatus::kNoMemory, rules::withRule(list, rule("one-more.com"), kMax + 1, next));
  TEST_ASSERT_NULL(next.get());
  expectStatus(RuleStatus::kNoMemory, rules::withoutRule(list, rule(longName(3)), next));
  TEST_ASSERT_NULL(next.get());
  TEST_ASSERT_TRUE(before == textOf(list));
}

// ---- without duplicates (settings import) ----

static void test_unique_rules() {
  RuleList list(HeapMemory::get());
  {
    rules::UniqueRules u(list, 3);
    using A = rules::UniqueRules::Added;
    const auto add = [&](const char* s) { return static_cast<int>(u.add(rule(s))); };
    TEST_ASSERT_EQUAL(static_cast<int>(A::kAdded), add("a.com"));
    TEST_ASSERT_EQUAL(static_cast<int>(A::kAdded), add("b.a.com"));
    TEST_ASSERT_EQUAL(static_cast<int>(A::kDuplicate), add("a.com"));
    TEST_ASSERT_EQUAL(static_cast<int>(A::kAdded), add("c.com"));
    TEST_ASSERT_EQUAL(static_cast<int>(A::kDuplicate), add("b.a.com"));  // no room needed
    TEST_ASSERT_EQUAL(static_cast<int>(A::kFull), add("d.com"));
  }
  expectText("a.com\nb.a.com\nc.com\n", list);
}

static void test_unique_rules_finds_each_of_a_full_list() {
  RuleList list(HeapMemory::get());
  rules::UniqueRules u(list, kMax);
  for (int round = 0; round < 2; round++)
    for (size_t i = 0; i < kMax; i++)
      TEST_ASSERT_EQUAL(
          static_cast<int>(round ? rules::UniqueRules::Added::kDuplicate : rules::UniqueRules::Added::kAdded),
          static_cast<int>(u.add(rule(longName(i)))));
  TEST_ASSERT_EQUAL(kMax, list.count());
}

static void test_unique_rules_without_memory() {
  HeapMemory::limit = 0;
  RuleList none(HeapMemory::get());
  rules::UniqueRules noTable(none, kMax);
  TEST_ASSERT_EQUAL(static_cast<int>(rules::UniqueRules::Added::kNoMemory),
                    static_cast<int>(noTable.add(rule("a.com"))));
  HeapMemory::limit = 50000;  // the table fits, the full list doesn't
  RuleList list(HeapMemory::get());
  rules::UniqueRules u(list, kMax);
  size_t i = 0;
  while (u.add(rule(longName(i))) == rules::UniqueRules::Added::kAdded) i++;
  TEST_ASSERT_TRUE(i > 10 && i < kMax);
  TEST_ASSERT_EQUAL(i, list.count());
  TEST_ASSERT_EQUAL(i * 254, list.bytes());
}

// ---- loading ----

static void test_reader_splits_lines_across_pieces() {
  RuleList list(HeapMemory::get());
  rules::RuleReader r(list, 3);
  const std::string text =
      "ADS.example.com\r\n\nnot a domain\n" + std::string(400, 'x') + ".com\n*.b.com\nc.com";
  for (const char c : text) TEST_ASSERT_TRUE(r.add(&c, 1));
  expectText("ads.example.com\nb.com\n", list);  // "c.com" may still go on
  TEST_ASSERT_TRUE(r.finish());
  expectText("ads.example.com\nb.com\nc.com\n", list);

  RuleList few(HeapMemory::get());
  rules::RuleReader limited(few, 1);
  TEST_ASSERT_TRUE(limited.add("a.com\nb.com\n", 12));
  TEST_ASSERT_TRUE(limited.finish());
  TEST_ASSERT_EQUAL(1, few.count());
}

static std::string fullText() {
  return textOf(fullList());
}

static void test_a_full_file_loads_in_a_few_allocations() {
  const std::string text = fullText();
  HeapMemory::reset();
  RuleList list(HeapMemory::get());
  rules::RuleReader r(list, kMax);
  for (size_t at = 0; at < text.size(); at += 256)
    TEST_ASSERT_TRUE(r.add(text.data() + at, std::min<size_t>(256, text.size() - at)));
  TEST_ASSERT_TRUE(r.finish());
  TEST_ASSERT_TRUE(text == textOf(list));
  TEST_ASSERT_LESS_OR_EQUAL(12, HeapMemory::allocs);  // not one per rule
  list.trim();
  TEST_ASSERT_EQUAL(text.size(), HeapMemory::used);
  TEST_ASSERT_TRUE(text == textOf(list));
}

static void test_trim_without_memory_keeps_the_list() {
  RuleList list = listOf({"a.com"});
  HeapMemory::limit = HeapMemory::used;
  list.trim();
  expectText("a.com\n", list);
  HeapMemory::limit = SIZE_MAX;
  TEST_ASSERT_TRUE(list.add(rule("b.com")));
}

// As BlocklistManager::loadRules() does it: running out of memory at any point leaves the
// load incomplete, so an edit can't save the shorter list over the file.
static void test_a_load_without_memory_is_incomplete() {
  const std::string text = fullText();
  MemFileSystem fs;
  fs.put("/custom.txt", MemFileSystem::Bytes(text.begin(), text.end()));
  for (const size_t limit : {size_t{0}, size_t{3000}, size_t{100000}, size_t{300000}}) {
    HeapMemory::limit = limit;
    util::SafeFile f(fs, "/custom.txt");
    RuleList list(HeapMemory::get());
    rules::RuleReader r(list, kMax);
    const auto sink = [&](const char* p, size_t n) { return r.add(p, n); };
    TEST_ASSERT_EQUAL(static_cast<int>(util::LoadResult::kFailed), static_cast<int>(f.load(sink)));
    TEST_ASSERT_TRUE(f.loadIncomplete());
    TEST_ASSERT_FALSE(f.save("x", 1));
    TEST_ASSERT_TRUE(text.compare(0, list.bytes(), textOf(list)) == 0);  // whole rules only
  }
}

static void test_the_last_line_can_run_out_of_memory_too() {
  RuleList list(HeapMemory::get());
  rules::RuleReader r(list, kMax);
  TEST_ASSERT_TRUE(r.add("a.com", 5));
  HeapMemory::limit = 0;
  TEST_ASSERT_FALSE(r.finish());
  TEST_ASSERT_EQUAL(0, list.count());
}

int main(int, char**) {
  UNITY_BEGIN();
  RUN_TEST(test_block_grows_and_fails_without_losing_anything);
  RUN_TEST(test_block_takes_the_exact_size_if_double_does_not_fit);
  RUN_TEST(test_block_moves);
  RUN_TEST(test_a_block_without_memory_stays_empty);
  RUN_TEST(test_text_is_the_file_format);
  RUN_TEST(test_a_rule_that_only_half_fits_is_left_out);
  RUN_TEST(test_edits_make_a_new_list);
  RUN_TEST(test_edits_that_change_nothing);
  RUN_TEST(test_only_whole_names_match);
  RUN_TEST(test_a_full_list_of_the_longest_names);
  RUN_TEST(test_edits_without_memory_change_nothing);
  RUN_TEST(test_unique_rules);
  RUN_TEST(test_unique_rules_finds_each_of_a_full_list);
  RUN_TEST(test_unique_rules_without_memory);
  RUN_TEST(test_reader_splits_lines_across_pieces);
  RUN_TEST(test_a_full_file_loads_in_a_few_allocations);
  RUN_TEST(test_trim_without_memory_keeps_the_list);
  RUN_TEST(test_a_load_without_memory_is_incomplete);
  RUN_TEST(test_the_last_line_can_run_out_of_memory_too);
  return UNITY_END();
}
