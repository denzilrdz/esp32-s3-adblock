// Tests for custom rules with "*": their normal form (rules/rule_domain), the matcher
// (blocklist/pattern_set), and what the lists and lookups do with them.

#include <unity.h>

#include <algorithm>
#include <chrono>
#include <cstring>
#include <random>
#include <string>
#include <vector>

#include "blocklist/matcher.h"
#include "blocklist/pattern_set.h"
#include "fakes/heap_memory.h"
#include "rules/rule_domain.h"
#include "rules/rule_list.h"

using blocklist::MatchResult;
using blocklist::MatchSource;
using blocklist::Pattern;
using blocklist::PatternSet;
using rules::Rule;
using rules::RuleList;
using rules::RuleStatus;

void setUp() {
  HeapMemory::reset();
}
void tearDown() {}

static std::string normal(const std::string& in) {
  char out[rules::kMaxRuleDomain + 1];
  return rules::normaliseRule(in.data(), in.size(), out, sizeof(out)) ? out : "-";
}

static bool fits(const std::string& pattern, const std::string& name) {
  return Pattern(pattern.data(), pattern.size()).matches(name.data(), name.size());
}

static void test_normal_form() {
  const struct {
    const char *in, *out;
  } cases[] = {
      {"ads*.example.com", "ads*.example.com"},
      {"  ADS*.Example.COM. ", "ads*.example.com"},
      {"*doubleclick*", "*doubleclick*"},
      {"**double***click**", "*double*click*"},
      {"*.xyz", "*.xyz"},
      {"*.ads*.com", "ads*.com"},  // what is below a rule is covered anyway
      {"*.*.ads*.com", "ads*.com"},
      {".ads*.com", "ads*.com"},
      {"ads.*", "ads.*"},
      {"_x-1*.net", "_x-1*.net"},
      {"*.ru", "*.ru"},
      // Domains stay what they were.
      {"*.example.com", "example.com"},
      {"**.example.com", "example.com"},
      {"*.*.example.com", "example.com"},
      {"Example.com", "example.com"},
      // No rule at all.
      {"", "-"},
      {"*", "-"},
      {"***", "-"},
      {"*.*", "-"},
      {"*.", "-"},
      {"*a*", "-"},
      {"a*", "-"},
      {"*-_.-*", "-"},
      {"xyz", "-"},
      {".xyz", "-"},
      {"ads*..com", "-"},
      {"ads *.com", "-"},
      {"ads*.com/x", "-"},
      {"ads?.com", "-"},
      {"b\xc3\xbc*.de", "-"},
  };
  for (const auto& c : cases) TEST_ASSERT_EQUAL_STRING_MESSAGE(c.out, normal(c.in).c_str(), c.in);
  for (const auto& c : cases)  // the normal form of a normal form is itself
    if (strcmp(c.out, "-") != 0) TEST_ASSERT_EQUAL_STRING(c.out, normal(c.out).c_str());

  const std::string longest = std::string(blocklist::kMaxPatternText - 1, 'a') + "*";
  TEST_ASSERT_EQUAL_STRING(longest.c_str(), normal(longest).c_str());
  TEST_ASSERT_EQUAL_STRING("-", normal("a" + longest).c_str());
  TEST_ASSERT_EQUAL_STRING("-", normal(std::string(5000, 'a') + "*").c_str());
  TEST_ASSERT_EQUAL_STRING("*ab*", normal(std::string(5000, '*') + "ab*").c_str());
  TEST_ASSERT_EQUAL_STRING("-", normal(std::string("ab\0*", 4)).c_str());
  char small[100];
  TEST_ASSERT_FALSE(rules::normaliseRule("ads*", 4, small, sizeof(small)));
}

static void test_what_matches() {
  const struct {
    const char *pattern, *name;
    bool yes;
  } cases[] = {
      {"ads*.example.com", "ads1.example.com", true},
      {"ads*.example.com", "ads-eu.example.com", true},
      {"ads*.example.com", "ads.example.com", true},         // "*" can be nothing
      {"ads*.example.com", "ads.eu.example.com", true},      // dots too
      {"ads*.example.com", "x.y.ads1.example.com", true},    // below it, like every rule
      {"ads*.example.com", "badads1.example.com", false},    // but not in the middle of a label
      {"ads*.example.com", "badads.ads.example.com", true},  // a later label fits
      {"ads*.example.com", "example.com", false},
      {"ads*.example.com", "ads1.example.com.evil.net", false},
      {"*doubleclick*", "doubleclick.net", true},
      {"*doubleclick*", "ad.g.doubleclick.net", true},
      {"*doubleclick*", "mydoubleclicker.org", true},
      {"*doubleclick*", "double.click.net", false},
      {"*.xyz", "shop.xyz", true},
      {"*.xyz", "a.b.shop.xyz", true},
      {"*.xyz", "xyz", false},
      {"*.xyz", "shop.axyz", false},
      {"*.xyz", "shop.xyz.com", false},
      {"ads.*", "ads.example.com", true},
      {"ads.*", "www.ads.example.com", true},
      {"ads.*", "ads", false},
      {"*aab*", "aaab.com", true},  // the search has to step back by one
      {"abab*", "x.abaabab.abab", true},
      {"ads*ads", "ads", false},  // one place can't serve both parts
      {"ads*ads", "adsads", true},
      {"*ab*ba*", "aba.com", false},
      {"*ab*ba*", "abba.com", true},
      {"a1*b2*c3", "a1.b2.c3", true},
      {"a1*b2*c3", "a1.c3.b2", false},
  };
  for (const auto& c : cases)
    TEST_ASSERT_EQUAL_MESSAGE(c.yes, fits(c.pattern, c.name),
                              (std::string(c.pattern) + " " + c.name).c_str());
  TEST_ASSERT_FALSE(fits("example.com", "example.com"));  // no pattern
  TEST_ASSERT_FALSE(fits("ads*", ""));
  TEST_ASSERT_FALSE(fits(std::string(blocklist::kMaxPatternText, 'a') + "*", std::string(200, 'a')));
}

// The definition, without any care for time.
static bool slow(const char* p, const char* pe, const char* s, const char* se) {
  if (p == pe) return s == se;
  if (*p == '*') {
    for (;; s++) {
      if (slow(p + 1, pe, s, se)) return true;
      if (s == se) return false;
    }
  }
  return s != se && *p == *s && slow(p + 1, pe, s + 1, se);
}
static bool byDefinition(const std::string& p, const std::string& name) {
  for (size_t at = 0; at <= name.size(); at++)
    if ((at == 0 || name[at - 1] == '.') &&
        slow(p.data(), p.data() + p.size(), name.data() + at, name.data() + name.size()))
      return true;
  return false;
}

static void test_random_patterns_match_by_definition() {
  std::mt19937 rng(7);
  const auto word = [&](const char* letters, size_t most) {
    std::string s;
    for (size_t n = rng() % most + 1; n; n--) s += letters[rng() % strlen(letters)];
    return s;
  };
  size_t yes = 0;
  for (int i = 0; i < 200000; i++) {
    const std::string p = normal(word("aab.*", 9)), name = word("aaab.", 14);
    if (p.find('*') == std::string::npos) continue;
    const bool want = byDefinition(p, name);
    yes += want;
    TEST_ASSERT_EQUAL_MESSAGE(want, fits(p, name), (p + " " + name).c_str());
  }
  TEST_ASSERT_GREATER_THAN(5000, yes);
}

// The names and patterns that make a plain search try ~100 letters at every place. Compared with one
// that looks at each letter once, so that the speed of the computer doesn't matter.
static void test_the_worst_patterns_end_soon() {
  const std::string name(253, 'a');
  const std::string stars = "*" + std::string(97, 'a') + "b*";
  std::string many;
  while (many.size() < blocklist::kMaxPatternText - 4) many += "*aa";
  many += "*b*";
  const auto cost = [&](const std::string& text) {
    const Pattern p(text.data(), text.size());
    auto best = std::chrono::steady_clock::duration::max();
    for (int run = 0; run < 15; run++) {
      const auto start = std::chrono::steady_clock::now();
      for (int i = 0; i < 300; i++) TEST_ASSERT_FALSE(p.matches(name.data(), name.size()));
      best = std::min(best, std::chrono::steady_clock::now() - start);
    }
    return std::chrono::duration<double, std::micro>(best).count();
  };
  const double once = cost("*b*");
  for (const std::string& p : {stars, std::string(97, 'a') + "b*", many})
    TEST_ASSERT_TRUE_MESSAGE(cost(p) < 12 * once, p.c_str());
}

static void test_a_set_finds_the_first_and_can_skip_one() {
  PatternSet set(HeapMemory::get());
  TEST_ASSERT_NULL(set.match("ads1.com", 8));
  TEST_ASSERT_TRUE(set.reserve(3));
  for (const char* p : {"*.net", "ads*", "*ds1*"}) set.add(p, strlen(p));
  const auto match = [&](const char* name, const char* skip) {
    const Pattern* p = set.match(name, strlen(name), skip);
    return p ? std::string(p->text(), p->size()) : "";
  };
  TEST_ASSERT_EQUAL_STRING("ads*", match("ads1.com", nullptr).c_str());
  TEST_ASSERT_EQUAL_STRING("*ds1*", match("ads1.com", "ads*").c_str());
  TEST_ASSERT_EQUAL_STRING("ads*", match("ads1.com", "ads").c_str());
  TEST_ASSERT_EQUAL_STRING("", match("ads2.com", "ads*").c_str());
}

static void test_the_order_of_all_rules() {
  blocklist::IndexHolder index;
  blocklist::Matcher m(index);
  const auto set = [](std::vector<const char*> names) {
    blocklist::DomainSet s(HeapMemory::get());
    for (const char* n : names) s.add(n, strlen(n));
    s.finalize();
    return s;
  };
  const auto patterns = [](std::vector<const char*> texts) {
    PatternSet s(HeapMemory::get());
    for (const char* t : texts) s.add(t, strlen(t));
    return s;
  };
  char text[blocklist::kMaxPatternText + 1];
  const auto expect = [&](const char* name, MatchSource source, const char* rule,
                          const char* skipAllow = nullptr, const char* skipBlock = nullptr) {
    blocklist::MatchTrace t;
    strcpy(text, "untouched");
    t.pattern = text;
    t.skipAllowPattern = skipAllow;
    t.skipBlockPattern = skipBlock;
    const MatchResult r = m.match(name, strlen(name), &t);
    TEST_ASSERT_EQUAL_MESSAGE(static_cast<int>(source), static_cast<int>(t.source), name);
    TEST_ASSERT_EQUAL(static_cast<int>(source == MatchSource::kNone          ? MatchResult::kNone
                                       : source == MatchSource::kCustomAllow ? MatchResult::kAllowed
                                                                             : MatchResult::kBlocked),
                      static_cast<int>(r));
    if (!skipAllow && !skipBlock)
      TEST_ASSERT_EQUAL(static_cast<int>(r), static_cast<int>(m.match(name, strlen(name))));
    if (source == MatchSource::kNone) return;
    TEST_ASSERT_EQUAL_STRING(
        rule, t.offset == blocklist::MatchTrace::kNoRule ? text : std::string(name + t.offset).c_str());
  };
  // Only patterns: the sets of names are empty.
  m.setCustom({}, {}, patterns({"ads*"}), {});
  expect("ads1.example", MatchSource::kCustomBlock, "ads*");
  expect("shop.example", MatchSource::kNone, "");
  TEST_ASSERT_EQUAL(static_cast<int>(dns::ListStep::kOwnBlock), static_cast<int>(m.step("ads1.example", 12)));
  TEST_ASSERT_TRUE(m.blocks("ads1.example", 12, true));  // a rule of your own, also while the list is paused

  m.setCustom(set({"tracker.example", "ads9.example"}), set({"ads2.example"}), patterns({"ads*", "*.xyz"}),
              patterns({"*good*"}));
  expect("x.ads2.example", MatchSource::kCustomAllow, "ads2.example");  // the exception to a pattern
  expect("ads3.example", MatchSource::kCustomBlock, "ads*");
  expect("ads9.example", MatchSource::kCustomBlock, "ads9.example");
  expect("good.tracker.example", MatchSource::kCustomAllow, "*good*");  // allow wins, pattern or not
  expect("adsgood.xyz", MatchSource::kCustomAllow, "*good*");
  expect("adsgood.xyz", MatchSource::kCustomBlock, "ads*", "*good*");
  expect("adsgood.xyz", MatchSource::kCustomBlock, "*.xyz", "*good*", "ads*");
  expect("good.tracker.example", MatchSource::kCustomBlock, "tracker.example", "*good*");
  expect("shop.example", MatchSource::kNone, "");

  m.setCustom({}, {});  // patterns go with the rest
  expect("ads3.example", MatchSource::kNone, "");
}

static Rule rule(const char* s) {
  return {s, strlen(s)};
}

static void test_domains_and_patterns_have_a_limit_each() {
  rules::RuleListPtr list = std::make_shared<RuleList>(HeapMemory::get()), next;
  const auto add = [&](const std::string& s) {
    const RuleStatus st = withRule(*list, {s.data(), s.size()}, 3, next);
    if (next) list = next;
    return static_cast<int>(st);
  };
  for (size_t i = 0; i < rules::kMaxPatterns; i++) TEST_ASSERT_EQUAL(0, add("ads" + std::to_string(i) + "*"));
  TEST_ASSERT_EQUAL(static_cast<int>(RuleStatus::kPatternsFull), add("more*"));
  TEST_ASSERT_EQUAL(0, add("ads1*"));  // there already
  for (const char* d : {"a.example", "b.example", "c.example"}) TEST_ASSERT_EQUAL(0, add(d));
  TEST_ASSERT_EQUAL(static_cast<int>(RuleStatus::kListFull), add("d.example"));
  TEST_ASSERT_EQUAL(rules::kMaxPatterns, list->patterns());
  TEST_ASSERT_EQUAL(rules::kMaxPatterns + 3, list->count());
  TEST_ASSERT_EQUAL(0, static_cast<int>(withoutRule(*list, rule("ads7*"), next)));
  TEST_ASSERT_EQUAL(rules::kMaxPatterns - 1, next->patterns());
  TEST_ASSERT_EQUAL(rules::kMaxPatterns + 2, next->count());
  TEST_ASSERT_FALSE(next->contains(rule("ads7*")));
  TEST_ASSERT_TRUE(next->contains(rule("ads8*")));
  list = next;
  TEST_ASSERT_EQUAL(0, add("more*"));

  // The same limits for what is read from flash, in any order.
  std::string file;
  for (int i = 0; i < 40; i++) file += "P" + std::to_string(i) + "*\nd" + std::to_string(i) + ".example\n*\n";
  RuleList read(HeapMemory::get());
  rules::RuleReader reader(read, 35);
  TEST_ASSERT_TRUE(reader.add(file.data(), file.size()) && reader.finish());
  TEST_ASSERT_EQUAL(rules::kMaxPatterns, read.patterns());
  TEST_ASSERT_EQUAL(rules::kMaxPatterns + 35, read.count());
  TEST_ASSERT_TRUE(read.contains(rule("p31*")) && read.contains(rule("d34.example")));
}

static void test_what_an_allow_rule_goes_over() {
  const auto over = [](const char* own, const char* allow) {
    RuleList l(HeapMemory::get());
    TEST_ASSERT_TRUE(l.add(rule(own)));
    Rule which;
    return !goesOver(l, allow, which) ? "no" : blocksItself(which, allow) ? "itself" : "below";
  };
  TEST_ASSERT_EQUAL_STRING("itself", over("ads*.shop.example", "ads1.shop.example"));
  TEST_ASSERT_EQUAL_STRING("below", over("ads*.shop.example", "shop.example"));
  TEST_ASSERT_EQUAL_STRING("no", over("ads*.shop.example", "workshop.example"));
  TEST_ASSERT_EQUAL_STRING("itself", over("*casino*", "casino.example"));
  TEST_ASSERT_EQUAL_STRING("no", over("*casino*", "shop.example"));
  TEST_ASSERT_EQUAL_STRING("below", over("ads1.example", "ads*"));
  TEST_ASSERT_EQUAL_STRING("no", over("shop.example", "ads*"));
}

int main(int, char**) {
  UNITY_BEGIN();
  RUN_TEST(test_normal_form);
  RUN_TEST(test_what_matches);
  RUN_TEST(test_random_patterns_match_by_definition);
  RUN_TEST(test_the_worst_patterns_end_soon);
  RUN_TEST(test_a_set_finds_the_first_and_can_skip_one);
  RUN_TEST(test_the_order_of_all_rules);
  RUN_TEST(test_domains_and_patterns_have_a_limit_each);
  RUN_TEST(test_what_an_allow_rule_goes_over);
  return UNITY_END();
}
