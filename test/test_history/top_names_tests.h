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
    if (i) TEST_ASSERT_TRUE(v[i - 1].count >= v[i].count);
  }
}

// Many more different names than counters: the promised bounds hold for every name.
inline void test_error_bound_with_far_more_names_than_counters() {
  for (uint32_t seed = 1; seed <= 4; seed++) {
    Names t(seed);
    std::mt19937 rnd(seed);
    std::map<std::string, uint32_t> truth;
    const uint32_t total = 60000;
    for (uint32_t i = 0; i < total; i++) {
      // Half of it a long tail of 20,000 names, half of it 40 popular ones.
      const std::string n = rnd() % 2 ? "tail" + std::to_string(rnd() % 20000) + ".example"
                                      : "top" + std::to_string(rnd() % 40 * (rnd() % 40) / 40) + ".example";
      truth[n]++;
      t.add(n);
    }
    TEST_ASSERT_GREATER_THAN(10000, truth.size());
    const uint32_t bound = total / TopNames::kNames;
    const auto v = t.all();
    TEST_ASSERT_EQUAL_UINT(TopNames::kNames, v.size());
    std::map<std::string, uint32_t> got;
    uint64_t sum = 0;
    for (size_t i = 0; i < v.size(); i++) {
      TEST_ASSERT_TRUE(got.emplace(v[i].name, v[i].count).second);  // no name twice
      TEST_ASSERT_TRUE(v[i].count >= truth[v[i].name]);
      TEST_ASSERT_TRUE(v[i].count <= truth[v[i].name] + bound);
      if (i) TEST_ASSERT_TRUE(v[i - 1].count >= v[i].count);
      sum += v[i].count;
    }
    TEST_ASSERT_TRUE(sum == total);  // nothing lost: what makes the bound hold
    for (const auto& n : truth)
      if (n.second > bound) TEST_ASSERT_EQUAL_UINT(1, got.count(n.first));
    // The ten most often are right when they stand out by more than the error.
    TEST_ASSERT_EQUAL_STRING("top0.example", v[0].name);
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
  TEST_ASSERT_EQUAL_STRING("new.example", e.name);
  TEST_ASSERT_EQUAL_UINT32(2, e.count);  // 1 taken over: within N / kNames
  TEST_ASSERT_EQUAL_UINT32(2, e.client);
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
  RUN_TEST(test_error_bound_with_far_more_names_than_counters);
  RUN_TEST(test_who_asked_most);
  RUN_TEST(test_a_replaced_name_leaves_nothing_behind);
  RUN_TEST(test_long_root_and_similar_names);
  RUN_TEST(test_colliding_names_stay_bounded);
  RUN_TEST(test_clear_and_wipe);
}

}  // namespace top_names_tests
