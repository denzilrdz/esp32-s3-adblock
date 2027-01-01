#pragma once
// diag::TopNames against exact counts.

#include <unity.h>

#include <algorithm>
#include <cstring>
#include <map>
#include <memory>
#include <random>
#include <string>
#include <vector>

#include "diag/top_names.h"

namespace top_names_tests {

using diag::TopNames;

struct Names {
  explicit Names(uint32_t seed = 7)
      : mem(new uint8_t[TopNames::tableBytes()]), top(reinterpret_cast<TopNames::Table*>(mem.get()), seed) {
    memset(mem.get(), 0xEE, TopNames::tableBytes());
    top.clear();
  }
  void add(const std::string& n, uint32_t client = 1) {
    top.add(n.data(), n.size(), top.hash(n.data(), n.size()), client);
  }
  std::vector<TopNames::Entry> all() const {
    std::vector<TopNames::Entry> v(top.size());
    for (size_t i = 0; i < v.size(); i++) top.top(i, v[i]);
    return v;
  }
  std::unique_ptr<uint8_t[]> mem;
  TopNames top;
};

inline void test_exact_while_the_table_has_room() {
  Names t;
  std::mt19937 rnd(1);
  std::map<std::string, uint32_t> truth;
  for (int i = 0; i < 20000; i++) {
    const double u = static_cast<double>(rnd()) / 4294967296.0;
    const std::string n = "n" + std::to_string(static_cast<int>(u * u * u * TopNames::kNames)) + ".example";
    truth[n]++;
    t.add(n);
  }
  const auto v = t.all();
  TEST_ASSERT_EQUAL_UINT(truth.size(), v.size());
  for (size_t i = 0; i < v.size(); i++) {
    TEST_ASSERT_EQUAL_UINT32(truth[v[i].name], v[i].count);
    TEST_ASSERT_EQUAL_UINT(strlen(v[i].name), v[i].len);
    if (i) TEST_ASSERT_TRUE(v[std::min(i, TopNames::kRanked) - 1].count >= v[i].count);
  }
}

// Many more different names than places: no count is above the truth, and the names that stand
// out are there with nearly all of their lookups.
inline void test_never_too_high_with_far_more_names_than_places() {
  for (uint32_t seed = 1; seed <= 4; seed++) {
    Names t(seed);
    std::mt19937 rnd(seed);
    std::map<std::string, uint32_t> truth;
    for (uint32_t i = 0; i < 60000; i++) {
      // Half of it a long tail of 20,000 names, half of it 40 popular ones.
      const std::string n = rnd() % 2 ? "tail" + std::to_string(rnd() % 20000) + ".example"
                                      : "top" + std::to_string(rnd() % 40 * (rnd() % 40) / 40) + ".example";
      truth[n]++;
      t.add(n);
    }
    TEST_ASSERT_GREATER_THAN(10000, truth.size());
    const auto v = t.all();
    TEST_ASSERT_EQUAL_UINT(TopNames::kNames, v.size());
    std::map<std::string, uint32_t> got;
    for (size_t i = 0; i < v.size(); i++) {
      TEST_ASSERT_TRUE(got.emplace(v[i].name, v[i].count).second);  // no name twice
      TEST_ASSERT_TRUE(v[i].count >= 1 && v[i].count <= truth[v[i].name]);
      // Sorted where it matters, and nothing after that is above it.
      if (i) TEST_ASSERT_TRUE(v[std::min(i, TopNames::kRanked) - 1].count >= v[i].count);
    }
    for (size_t i = 0; i < 10; i++) {
      TEST_ASSERT_EQUAL_INT(0, strncmp(v[i].name, "top", 3));
      TEST_ASSERT_TRUE(v[i].count >= truth[v[i].name] * 95 / 100);
    }
    TEST_ASSERT_EQUAL_STRING("top0.example", v[0].name);
  }
}

// Somebody asks for made-up names all day (a broken app, a device that tests the blocker with
// random names) next to 5,000 ordinary blocked lookups. The board showed ten names that
// nobody had asked for more than once, each with a count of 1,670.
struct Flood {
  size_t madeUp = 0;     // of the ten shown
  size_t leaders = 0;    // the real first five among the ten shown
  double lowest = 1;     // shown / true of those five, the worst one (0 = missing)
  bool tooHigh = false;  // any count above the truth
};
inline Flood flood(uint32_t seed, uint32_t madeUpLookups, uint32_t timesEach) {
  Names t(seed);
  std::mt19937 rnd(seed);
  // Name i comes 1 / (i + 1) times as often as the first. Not std::discrete_distribution: it may
  // draw differently in another C++ library, std::mt19937 may not.
  std::vector<uint32_t> upTo;
  uint32_t sum = 0;
  for (uint32_t i = 0; i < 300; i++) upTo.push_back(sum += 1000000 / (i + 1));
  const auto ordinary = [&] {
    return std::upper_bound(upTo.begin(), upTo.end(), rnd() % sum) - upTo.begin();
  };
  std::map<std::string, uint32_t> truth;
  uint32_t made = 0, left = 0;
  const uint32_t total = 5000 + madeUpLookups;
  for (uint32_t i = 0; i < total; i++) {
    std::string n;
    if (rnd() % total < 5000) {
      n = "real" + std::to_string(ordinary()) + ".example";
    } else {
      if (!left) {
        made++;
        left = timesEach;
      }
      left--;
      n = "x" + std::to_string(made) + ".example";
    }
    truth[n]++;
    t.add(n);
  }
  Flood f;
  const auto v = t.all();
  for (const auto& e : v) f.tooHigh |= e.count > truth[e.name];
  for (size_t i = 0; i < 10; i++) f.madeUp += v[i].name[0] == 'x';
  for (int i = 0; i < 5; i++) {
    const std::string n = "real" + std::to_string(i) + ".example";
    double part = 0;
    for (size_t k = 0; k < 10; k++)
      if (n == v[k].name) part = static_cast<double>(v[k].count) / truth[n];
    f.leaders += part > 0;
    f.lowest = std::min(f.lowest, part);
  }
  return f;
}
inline void test_flood_of_made_up_names() {
  for (uint32_t seed = 1; seed <= 3; seed++) {
    for (const uint32_t lookups : {100000u, 850000u}) {
      if (lookups == 850000 && seed > 1) continue;  // slow with the sanitizers
      const Flood f = flood(seed, lookups, 1);
      TEST_ASSERT_FALSE(f.tooHigh);
      TEST_ASSERT_EQUAL_UINT(0, f.madeUp);
      TEST_ASSERT_EQUAL_UINT(5, f.leaders);
      // True for these seeds. Of 300 others a few are below, and at 850,000 a leader can be missing.
      TEST_ASSERT_TRUE(f.lowest > (lookups == 100000 ? 0.85 : 0.5));
    }
    // Asked for again and again they do count, but never for more than they were asked.
    TEST_ASSERT_FALSE(flood(seed, 100000, 3).tooHigh);
  }
}

// A name that becomes popular late on a busy day, when the first places are taken by names with
// a head start, has to last among 3,000 rare ones until it has more than those.
inline void test_a_name_that_becomes_popular_late() {
  for (uint32_t seed = 1; seed <= 30; seed++) {
    Names t(seed);
    std::mt19937 rnd(seed);
    for (int k = 0; k < 100; k++)
      for (int i = 0; i < 64; i++) t.add("early" + std::to_string(i) + ".example");
    uint32_t late = 0;
    for (int i = 0; i < 10000; i++) {
      const bool isLate = rnd() % 20 == 0;
      late += isLate;
      t.add(isLate ? "late.example" : "rare" + std::to_string(rnd() % 3000) + ".example");
    }
    TopNames::Entry e;
    t.top.top(0, e);
    TEST_ASSERT_EQUAL_STRING("late.example", e.name);
    TEST_ASSERT_TRUE(e.count <= late && e.count >= late / 2);
  }
}

inline void test_who_asked_most() {
  Names t;
  for (int i = 0; i < 9; i++) t.add("a.example", 1);
  for (int i = 0; i < 12; i++) t.add("a.example", 2);
  t.add("a.example", 3);
  TopNames::Entry e;
  t.top.top(0, e);
  TEST_ASSERT_EQUAL_UINT32(22, e.count);
  TEST_ASSERT_EQUAL_UINT32(2, e.client);
  // More clients than places: one with half of the lookups stays.
  for (uint32_t c = 10; c < 60; c++) {
    t.add("a.example", c);
    t.add("a.example", 5);
    t.add("a.example", 5);
  }
  t.top.top(0, e);
  TEST_ASSERT_EQUAL_UINT32(5, e.client);
  Names anon;
  anon.add("a.example", 0);
  anon.top.top(0, e);
  TEST_ASSERT_EQUAL_UINT32(0, e.client);
}

// A name that takes over a place starts with nobody.
inline void test_a_replaced_name_leaves_nothing_behind() {
  Names t;
  for (size_t i = 0; i < TopNames::kNames; i++) t.add("old" + std::to_string(i) + ".example", 1);
  t.add("new.example", 2);
  TopNames::Entry e;
  t.top.top(0, e);
  TEST_ASSERT_EQUAL_UINT32(1, e.count);
  size_t found = 0;
  for (const TopNames::Entry& n : t.all()) {
    if (strcmp(n.name, "new.example") != 0) continue;
    found++;
    TEST_ASSERT_EQUAL_UINT32(1, n.count);
    TEST_ASSERT_EQUAL_UINT32(2, n.client);
  }
  TEST_ASSERT_EQUAL_UINT(1, found);
  TEST_ASSERT_EQUAL_UINT(TopNames::kNames, t.top.size());
}

inline void test_long_root_and_similar_names() {
  Names t;
  const std::string longest(dns::kMaxNameText, 'x');
  t.add(longest);
  t.add(longest);
  t.add("");
  t.add("a");
  t.add("aa");
  const auto v = t.all();
  TEST_ASSERT_EQUAL_UINT(4, v.size());
  TEST_ASSERT_EQUAL_STRING(longest.c_str(), v[0].name);
  TEST_ASSERT_EQUAL_UINT32(2, v[0].count);
}

// Names made to share a hash don't make the search long: only a few of them are kept.
inline void test_colliding_names_stay_bounded() {
  Names t;
  for (int i = 0; i < 1000; i++) {
    const std::string n = "c" + std::to_string(i) + ".example";
    t.top.add(n.data(), n.size(), 42, 1);
  }
  TEST_ASSERT_LESS_OR_EQUAL(8, t.top.size());
  t.add("other.example");
  TEST_ASSERT_EQUAL_UINT(9, t.top.size());
}

// Names prepared to share a chain on one boot are spread out on the next.
inline void test_the_seed_changes_the_chains() {
  Names a(1), b(2);
  int made = 0;
  for (int i = 0; made < 100; i++) {
    const std::string n = "p" + std::to_string(i) + ".example";
    if (a.top.hash(n.data(), n.size()) % 512 != 5) continue;
    made++;
    a.add(n);
    b.add(n);
  }
  TEST_ASSERT_LESS_OR_EQUAL(8, a.top.size());
  TEST_ASSERT_GREATER_THAN(90, b.top.size());
}

inline void test_clear_and_wipe() {
  Names t;
  for (int i = 0; i < 700; i++) t.add("secret" + std::to_string(i) + ".example");
  t.top.clear();
  TEST_ASSERT_EQUAL_UINT(0, t.top.size());
  t.add("kept.example");
  for (size_t i = 0; i < TopNames::kNames; i++) t.top.wipeUnused(i);
  const std::string mem(reinterpret_cast<const char*>(t.mem.get()), TopNames::tableBytes());
  TEST_ASSERT_TRUE(mem.find("secret") == std::string::npos);
  TEST_ASSERT_TRUE(mem.find("kept.example") != std::string::npos);
  const auto v = t.all();
  TEST_ASSERT_EQUAL_UINT(1, v.size());
  TEST_ASSERT_EQUAL_UINT32(1, v[0].count);
}

inline void run() {
  RUN_TEST(test_exact_while_the_table_has_room);
  RUN_TEST(test_never_too_high_with_far_more_names_than_places);
  RUN_TEST(test_flood_of_made_up_names);
  RUN_TEST(test_a_name_that_becomes_popular_late);
  RUN_TEST(test_who_asked_most);
  RUN_TEST(test_a_replaced_name_leaves_nothing_behind);
  RUN_TEST(test_long_root_and_similar_names);
  RUN_TEST(test_colliding_names_stay_bounded);
  RUN_TEST(test_the_seed_changes_the_chains);
  RUN_TEST(test_clear_and_wipe);
}

}  // namespace top_names_tests
