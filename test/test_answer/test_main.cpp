// Tests for lib/core/dns/answer_check: answers that lead to a blocked name through a CNAME, and
// public names that point into the home. Security-relevant: the cache has one answer for everybody,
// so each reply must be decided for the device that gets it, with the rules of now.

#include <unity.h>

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <memory>
#include <random>
#include <set>
#include <string>
#include <vector>

#include "cache/response_cache.h"
#include "dns/answer_check.h"
#include "fakes/dns_builder.h"
#include "fakes/fake_clock.h"

using dns::AnswerChecks;
using dns::AnswerVerdict;
using dns::ListStep;
using dns::ProfileStep;
using testdns::Bytes;

namespace {

uint32_t ip(uint8_t a, uint8_t b, uint8_t c, uint8_t d) {  // network byte order
  const uint8_t bytes[4] = {a, b, c, d};
  uint32_t v;
  memcpy(&v, bytes, 4);
  return v;
}
const uint32_t kPhone = ip(192, 168, 1, 20), kTablet = ip(192, 168, 1, 21);
constexpr uint8_t kKids = 3;

bool covers(const std::set<std::string>& names, const std::string& n) {
  for (size_t at = 0;;) {
    if (names.count(n.substr(at))) return true;
    at = n.find('.', at);
    if (at == std::string::npos) return false;
    at++;
  }
}

struct Home final : dns::IAnswerSources {
  std::set<std::string> list, block, allow, kidsBlock, kidsAllow;
  bool paused = false;
  uint32_t pausedFor = 0;
  int asked = 0;
  std::vector<uint32_t> refused;

  uint8_t answerProfile(uint32_t c) override {
    asked++;
    return c == kTablet ? kKids : 0;
  }
  ProfileStep answerProfileStep(uint8_t profile, const char* n, size_t len) override {
    TEST_ASSERT_EQUAL(kKids, profile);
    const std::string name(n, len);
    return covers(kidsAllow, name)   ? ProfileStep::kAllowed
           : covers(kidsBlock, name) ? ProfileStep::kBlocked
                                     : ProfileStep::kNone;
  }
  ListStep answerListStep(const char* n, size_t len) override {
    asked++;
    const std::string name(n, len);
    return covers(allow, name)   ? ListStep::kAllowed
           : covers(block, name) ? ListStep::kOwnBlock
           : covers(list, name)  ? ListStep::kMainList
                                 : ListStep::kNone;
  }
  bool blockingOn() override { return !paused; }
  bool listPaused(uint32_t c, uint8_t) override { return c == pausedFor; }
  void recordRefused(uint32_t c) override { refused.push_back(c); }
};

Home home;
AnswerVerdict verdict;

dns::Query question(const std::string& name, uint16_t type = dns::kTypeA, bool edns = true) {
  testdns::QueryOpts o;
  o.edns = edns;
  const Bytes b = testdns::makeQuery(name, type, o);
  dns::Query q;
  TEST_ASSERT_EQUAL(static_cast<int>(dns::ParseStatus::kOk),
                    static_cast<int>(dns::parseQuery(b.data(), b.size(), q)));
  return q;
}

Bytes wire(const std::string& name) {
  Bytes b;
  testdns::putName(b, name);
  return b;
}

// An answer of an upstream: records with uncompressed owner names.
struct Answer {
  Bytes b;
  explicit Answer(const std::string& name, uint16_t type = dns::kTypeA) {
    b = testdns::ResponseBuilder(0x1234, name, type).build();
  }
  Answer& add(size_t countAt, const std::string& owner, uint16_t type, const Bytes& rdata) {
    testdns::putName(b, owner);
    testdns::put16(b, type);
    testdns::put16(b, 1);
    testdns::put32(b, 300);
    testdns::put16(b, static_cast<uint16_t>(rdata.size()));
    b.insert(b.end(), rdata.begin(), rdata.end());
    const uint16_t n = static_cast<uint16_t>(testdns::get16(b, countAt) + 1);
    b[countAt] = static_cast<uint8_t>(n >> 8);
    b[countAt + 1] = static_cast<uint8_t>(n);
    return *this;
  }
  Answer& cname(const std::string& from, const std::string& to) { return add(6, from, 5, wire(to)); }
  Answer& a(const std::string& owner, const Bytes& v4 = {93, 184, 216, 34}) { return add(6, owner, 1, v4); }
};

bool refused(const Bytes& answer, const dns::Query& q, uint32_t client = kPhone, AnswerChecks c = {}) {
  // An exact copy on the heap: ASan sees any read past its end.
  const std::unique_ptr<uint8_t[]> exact(new uint8_t[answer.size()]);
  std::copy(answer.begin(), answer.end(), exact.get());
  return dns::refuseAnswer(home, q, client, exact.get(), answer.size(), c, verdict);
}

AnswerChecks rebindOnly() {
  AnswerChecks c;
  c.cname = false;
  c.rebind = true;
  return c;
}

void leadsTo(const char* target, bool byProfile = false) {
  TEST_ASSERT_EQUAL(static_cast<int>(AnswerVerdict::Why::kLeadsTo), static_cast<int>(verdict.why));
  TEST_ASSERT_EQUAL_STRING(target, verdict.target);
  TEST_ASSERT_EQUAL(strlen(target), verdict.targetLen);
  TEST_ASSERT_EQUAL(byProfile, verdict.byProfile);
}

const std::string kShop = "metrics.shop.example";
Bytes disguised() {
  return Answer(kShop)
      .cname(kShop, "shop.cdn.example")
      .cname("shop.cdn.example", "x.Tracker.Example")
      .a("x.tracker.example")
      .b;
}

}  // namespace

void setUp() {
  home = Home{};
  verdict = AnswerVerdict{};
}
void tearDown() {}

// ---- disguised trackers

static void test_a_name_that_leads_to_a_blocked_one_is_refused() {
  const dns::Query q = question(kShop);
  TEST_ASSERT_FALSE(refused(disguised(), q));
  TEST_ASSERT_TRUE(home.refused.empty());
  home.list = {"tracker.example"};
  TEST_ASSERT_TRUE(refused(disguised(), q));
  leadsTo("x.tracker.example");
  TEST_ASSERT_EQUAL(1, home.refused.size());
  TEST_ASSERT_EQUAL_HEX32(kPhone, home.refused[0]);
  home.list = {"cdn.example"};  // anywhere in the chain
  TEST_ASSERT_TRUE(refused(disguised(), q));
  leadsTo("shop.cdn.example");
  home.list.clear();
  home.block = {"tracker.example"};
  TEST_ASSERT_TRUE(refused(disguised(), q));
  AnswerChecks off;
  off.cname = false;
  TEST_ASSERT_FALSE(refused(disguised(), q, kPhone, off));
}

static void test_the_order_of_the_records_does_not_matter() {
  home.list = {"tracker.example"};
  TEST_ASSERT_TRUE(refused(Answer(kShop)
                               .a("t.tracker.example")
                               .cname("b.example", "t.tracker.example")
                               .cname(kShop, "b.example")
                               .b,
                           question(kShop)));
  leadsTo("t.tracker.example");
}

static void test_allow_rules() {
  const dns::Query q = question(kShop);
  home.list = {"tracker.example"};
  home.block = {"cdn.example"};
  home.allow = {"shop.example"};  // the name that was asked for: over the lists
  TEST_ASSERT_FALSE(refused(disguised(), q));
  TEST_ASSERT_FALSE(refused(disguised(), q, kTablet));
  home.kidsBlock = {"tracker.example"};  // but not over the limits of a profile
  TEST_ASSERT_FALSE(refused(disguised(), q));
  TEST_ASSERT_TRUE(refused(disguised(), q, kTablet));
  leadsTo("x.tracker.example", true);
  home.kidsAllow = {"shop.example"};  // only its own rule opens it
  TEST_ASSERT_FALSE(refused(disguised(), q, kTablet));
  home.kidsAllow.clear();
  home.allow = {"shop.example", "tracker.example"};  // nor does one for the target
  TEST_ASSERT_TRUE(refused(disguised(), q, kTablet));
  home.kidsBlock.clear();
  home.allow = {"tracker.example"};  // a target: only for itself
  TEST_ASSERT_TRUE(refused(disguised(), q));
  leadsTo("shop.cdn.example");
  home.block.clear();
  TEST_ASSERT_FALSE(refused(disguised(), q));
}

static void test_profile_rules_count_for_the_chain_of_their_devices_only() {
  const dns::Query q = question(kShop);
  home.kidsBlock = {"tracker.example"};
  TEST_ASSERT_FALSE(refused(disguised(), q, kPhone));
  TEST_ASSERT_TRUE(refused(disguised(), q, kTablet));
  leadsTo("x.tracker.example", true);
  home.paused = true;  // a pause is for ads, not for limits
  TEST_ASSERT_TRUE(refused(disguised(), q, kTablet));
  home.paused = false;
  home.kidsBlock.clear();
  home.list = {"tracker.example"};
  home.kidsAllow = {"tracker.example"};
  TEST_ASSERT_FALSE(refused(disguised(), q, kTablet));
  TEST_ASSERT_TRUE(refused(disguised(), q, kPhone));
  home.kidsAllow = {"shop.example"};
  TEST_ASSERT_FALSE(refused(disguised(), q, kTablet));
  // A limit is named before a hit of the lists, wherever they are in the chain.
  home.kidsAllow.clear();
  home.kidsBlock = {"tracker.example"};
  home.list = {"cdn.example"};
  TEST_ASSERT_TRUE(refused(disguised(), q, kTablet));
  leadsTo("x.tracker.example", true);
  TEST_ASSERT_TRUE(refused(disguised(), q, kPhone));
  leadsTo("shop.cdn.example");
}

static void test_pauses() {
  const dns::Query q = question(kShop);
  home.list = {"tracker.example"};
  home.paused = true;
  TEST_ASSERT_FALSE(refused(disguised(), q));
  home.paused = false;
  home.pausedFor = kPhone;  // on the help page: the main list only
  TEST_ASSERT_FALSE(refused(disguised(), q));
  TEST_ASSERT_TRUE(refused(disguised(), q, kTablet));
  home.block = {"cdn.example"};
  TEST_ASSERT_TRUE(refused(disguised(), q));
  leadsTo("shop.cdn.example");
}

static void test_the_boards_own_lookups_get_everything() {
  home.list = {"tracker.example"};
  AnswerChecks all;
  all.rebind = true;
  TEST_ASSERT_FALSE(refused(disguised(), question(kShop), ip(127, 0, 0, 1), all));
  TEST_ASSERT_FALSE(refused(Answer("x.example").a("x.example", {10, 0, 0, 1}).b, question("x.example"),
                            ip(127, 0, 0, 1), all));
}

// Most answers: nothing is asked, no lock taken.
static void test_a_plain_answer_costs_no_question() {
  AnswerChecks all;
  all.rebind = true;
  TEST_ASSERT_FALSE(refused(Answer("x.example").a("x.example").b, question("x.example"), kTablet, all));
  TEST_ASSERT_EQUAL(0, home.asked);
}

// The cache has the answer once; the decision is for the device and the rules of the moment.
static void test_one_cached_answer_for_devices_and_rules_that_differ() {
  cache::CacheConfig cfg;
  cfg.maxEntries = 16;
  cfg.arenaBytes = 8192;
  std::vector<uint64_t> memory(cache::ResponseCache::requiredBytes(cfg) / 8 + 1);
  FakeClock clock;
  cache::ResponseCache cache(cfg, memory.data(), clock);
  const dns::Query q = question(kShop);
  const Bytes answer = disguised();
  dns::ResponseInfo info;
  TEST_ASSERT_TRUE(dns::inspectResponse(answer.data(), answer.size(), info));
  TEST_ASSERT_TRUE(cache.insert(q, answer.data(), answer.size(), info));
  const auto served = [&](uint32_t client) {
    uint8_t copy[4096];
    const size_t n = cache.lookup(q, copy, sizeof(copy));
    TEST_ASSERT_EQUAL(answer.size(), n);
    return !dns::refuseAnswer(home, q, client, copy, n, {}, verdict);
  };
  home.kidsBlock = {"tracker.example"};
  for (int i = 0; i < 2; i++) {  // in turn: neither gets the decision of the other
    TEST_ASSERT_FALSE(served(kTablet));
    TEST_ASSERT_TRUE(served(kPhone));
  }
  home.kidsBlock.clear();
  TEST_ASSERT_TRUE(served(kTablet));
  home.block = {"tracker.example"};
  TEST_ASSERT_FALSE(served(kPhone));
  home.allow = {kShop};
  TEST_ASSERT_TRUE(served(kPhone));
  home.allow.clear();
  TEST_ASSERT_FALSE(served(kPhone));
}

// ---- hostile answers

static void test_a_label_with_odd_bytes_does_not_hide_the_tracker() {
  home.list = {"tracker.example"};
  Bytes target = {3, 1, '.', 0xFF};  // one label of three bytes, one of them a dot
  const Bytes rest = wire("tracker.example");
  target.insert(target.end(), rest.begin(), rest.end());
  TEST_ASSERT_TRUE(refused(Answer(kShop).add(6, kShop, 5, target).b, question(kShop)));
  leadsTo("???.tracker.example");
}

static void test_the_longest_target_fits() {
  const std::string label(63, 'a');
  const std::string longest = label + "." + label + "." + label + "." + std::string(53, 'b') + ".example";
  TEST_ASSERT_EQUAL(dns::kMaxNameText, longest.size());
  home.list = {std::string(53, 'b') + ".example"};
  TEST_ASSERT_TRUE(refused(Answer(kShop).cname(kShop, longest).b, question(kShop)));
  leadsTo(longest.c_str());
}

static void test_loops_and_long_chains_end() {
  home.list = {"tracker.example"};
  Answer loop(kShop);
  loop.cname(kShop, "b.example").cname("b.example", kShop);
  TEST_ASSERT_FALSE(refused(loop.b, question(kShop)));
  // A target that points at itself, and one that points at a pointer past the end.
  for (const Bytes& rdata : {Bytes{0xC0, 0}, Bytes{0xFF, 0xFF}, Bytes{}, Bytes{0x40}}) {
    Answer bad(kShop);
    bad.add(6, kShop, 5, rdata);
    if (rdata.size() == 2 && rdata[1] == 0) bad.b[bad.b.size() - 1] = static_cast<uint8_t>(bad.b.size() - 2);
    TEST_ASSERT_FALSE(refused(bad.b, question(kShop)));
  }
  Answer chain(kShop);
  for (size_t i = 1; i < dns::kMaxAnswerChain; i++) chain.cname(kShop, "h" + std::to_string(i) + ".example");
  Answer longer = chain;
  chain.cname(kShop, "tracker.example");
  TEST_ASSERT_TRUE(refused(chain.b, question(kShop)));
  longer.cname(kShop, "last.example").cname(kShop, "tracker.example");
  home.asked = 0;
  TEST_ASSERT_FALSE(refused(longer.b, question(kShop)));
  TEST_ASSERT_EQUAL(2 + dns::kMaxAnswerChain, home.asked);
}

static void test_a_chain_of_the_most_expensive_names_costs_no_more_than_a_few() {
  std::string labels;
  for (int i = 0; i < 123; i++) labels += "a.";
  const std::string longest = labels + "example";  // each label is hashed with all after it
  TEST_ASSERT_EQUAL(dns::kMaxNameText, longest.size());
  Answer chain(kShop);
  for (int i = 0; i < 12; i++) chain.cname(kShop, longest);
  TEST_ASSERT_FALSE(refused(chain.b, question(kShop)));
  TEST_ASSERT_EQUAL(2 + dns::kMaxChainText / dns::kMaxNameText, home.asked);
  home.list = {longest};
  TEST_ASSERT_TRUE(refused(chain.b, question(kShop)));
}

static void test_cut_and_random_answers_are_safe() {
  AnswerChecks all;
  all.rebind = true;
  home.list = {"tracker.example"};
  Bytes whole = disguised();
  whole[7]++;  // promises a record more
  for (size_t n = 0; n <= whole.size(); n++)
    refused(Bytes(whole.begin(), whole.begin() + n), question(kShop), kTablet, all);
  std::mt19937 rng(20261231);
  for (int i = 0; i < 20000; i++) {
    Bytes b = whole;
    for (unsigned k = 1 + rng() % 4; k; k--) b[rng() % b.size()] = static_cast<uint8_t>(rng());
    refused(b, question(kShop), kTablet, all);
    TEST_ASSERT_EQUAL(strlen(verdict.target), verdict.targetLen);
  }
}

// ---- public names that point into the home

static void test_home_addresses() {
  const uint8_t yes[][4] = {{10, 0, 0, 1},    {172, 16, 0, 1},  {172, 31, 255, 1},
                            {192, 168, 0, 1}, {169, 254, 1, 1}, {127, 0, 0, 1},
                            {0, 0, 0, 0},     {100, 64, 0, 1},  {100, 127, 255, 255}};
  const uint8_t no[][4] = {{9, 255, 255, 255}, {11, 0, 0, 1},    {172, 15, 0, 1},
                           {172, 32, 0, 1},    {192, 167, 0, 1}, {169, 253, 1, 1},
                           {100, 63, 0, 1},    {100, 128, 0, 1}, {1, 1, 1, 1}};
  for (const auto& a : yes) TEST_ASSERT_TRUE(dns::isHomeIpv4(a));
  for (const auto& a : no) TEST_ASSERT_FALSE(dns::isHomeIpv4(a));
  const Bytes v6[] = {{0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0},  // ::
                      {0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 1},
                      {0xFC, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 1},
                      {0xFD, 1, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 1},
                      {0xFE, 0x80, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 1},
                      {0xFE, 0xC0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 1},
                      {0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0xFF, 0xFF, 192, 168, 1, 1},
                      {0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 10, 0, 0, 1},
                      {0, 0x64, 0xFF, 0x9B, 0, 0, 0, 0, 0, 0, 0, 0, 192, 168, 1, 1}};
  for (const Bytes& a : v6) TEST_ASSERT_TRUE(dns::isHomeIpv6(a.data()));
  const Bytes other[] = {{0x26, 6, 0x47, 0, 0, 0, 0, 0, 0, 0, 0, 0, 10, 0, 0, 1},
                         {0xFE, 0x7F, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 1},
                         {0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0xFF, 0xFF, 1, 1, 1, 1},
                         {0, 0x64, 0xFF, 0x9B, 0, 0, 0, 0, 0, 0, 0, 0, 1, 1, 1, 1}};
  for (const Bytes& a : other) TEST_ASSERT_FALSE(dns::isHomeIpv6(a.data()));
}

static void test_a_public_name_that_points_home() {
  const dns::Query q = question("evil.example");
  const Bytes answer = Answer("evil.example").a("evil.example").a("evil.example", {192, 168, 1, 1}).b;
  TEST_ASSERT_FALSE(refused(answer, q));                       // off by default
  TEST_ASSERT_TRUE(refused(answer, q, kPhone, rebindOnly()));  // one of several is enough
  TEST_ASSERT_EQUAL(static_cast<int>(AnswerVerdict::Why::kHome), static_cast<int>(verdict.why));
  TEST_ASSERT_EQUAL_STRING("192.168.1.1", verdict.target);
  TEST_ASSERT_EQUAL(11, verdict.targetLen);
  TEST_ASSERT_EQUAL(1, home.refused.size());
  home.paused = true;  // not about ads, and the help page needs no login
  home.pausedFor = kPhone;
  TEST_ASSERT_TRUE(refused(answer, q, kPhone, rebindOnly()));
  home.allow = {"evil.example"};
  TEST_ASSERT_FALSE(refused(answer, q, kPhone, rebindOnly()));
  home.allow.clear();
  home.kidsAllow = {"evil.example"};
  TEST_ASSERT_FALSE(refused(answer, q, kTablet, rebindOnly()));
  const Bytes ula = {0xFD, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 1};
  TEST_ASSERT_TRUE(refused(Answer("evil.example", 28).add(6, "evil.example", 28, ula).b,
                           question("evil.example", 28), kPhone, rebindOnly()));
  TEST_ASSERT_EQUAL_STRING("fd00::1", verdict.target);
  // In the additional section, where a client may find it too; behind a CNAME.
  TEST_ASSERT_TRUE(refused(Answer("evil.example", 65).add(10, "x.example", 1, {10, 0, 0, 1}).b,
                           question("evil.example", 65), kPhone, rebindOnly()));
  AnswerChecks both;
  both.rebind = true;
  TEST_ASSERT_TRUE(
      refused(Answer("evil.example").cname("evil.example", "b.example").a("b.example", {127, 0, 0, 1}).b, q,
              kPhone, both));
  TEST_ASSERT_EQUAL_STRING("127.0.0.1", verdict.target);
  home = Home{};
  home.list = {"b.example"};  // more to say than the address
  TEST_ASSERT_TRUE(
      refused(Answer("evil.example").a("b.example", {127, 0, 0, 1}).cname("evil.example", "b.example").b, q,
              kPhone, both));
  leadsTo("b.example");
}

// What filtering DNS providers answer. It reaches the device itself, so it stays refused.
static void test_no_address_at_all_is_not_the_home() {
  const dns::Query q = question("ads.example");
  TEST_ASSERT_TRUE(refused(Answer("ads.example").a("ads.example", {0, 0, 0, 0}).b, q, kPhone, rebindOnly()));
  TEST_ASSERT_EQUAL(static_cast<int>(AnswerVerdict::Why::kNoAddress), static_cast<int>(verdict.why));
  TEST_ASSERT_EQUAL_STRING("0.0.0.0", verdict.target);
  uint8_t out[512];
  const size_t n = dns::buildRefusedReply(q, verdict, {}, out, sizeof(out));
  TEST_ASSERT_TRUE(n > 0);
  TEST_ASSERT_EQUAL(0, testdns::get16(Bytes(out, out + n), 6));  // NODATA
  TEST_ASSERT_TRUE(refused(Answer("ads.example", 28).add(6, "ads.example", 28, Bytes(16, 0)).b,
                           question("ads.example", 28), kPhone, rebindOnly()));
  TEST_ASSERT_EQUAL(static_cast<int>(AnswerVerdict::Why::kNoAddress), static_cast<int>(verdict.why));
  TEST_ASSERT_EQUAL_STRING("::", verdict.target);
  // An address of the home is named first, wherever it is.
  for (const bool first : {true, false}) {
    Answer a("ads.example");
    a.a("ads.example", first ? Bytes{10, 0, 0, 1} : Bytes{0, 0, 0, 0});
    a.a("ads.example", first ? Bytes{0, 0, 0, 0} : Bytes{10, 0, 0, 1});
    TEST_ASSERT_TRUE(refused(a.b, q, kPhone, rebindOnly()));
    TEST_ASSERT_EQUAL(static_cast<int>(AnswerVerdict::Why::kHome), static_cast<int>(verdict.why));
    TEST_ASSERT_EQUAL_STRING("10.0.0.1", verdict.target);
  }
  home.allow = {"ads.example"};
  TEST_ASSERT_FALSE(refused(Answer("ads.example").a("ads.example", {0, 0, 0, 0}).b, q, kPhone, rebindOnly()));
}

static void test_names_that_may_point_home() {
  for (const char* n : {"nas.lan", "db.internal", "x.home.arpa", "printer.local", "nas", "nas.home",
                        "192-168-1-5.abc.plex.direct", "192-168-1-5.nas.direct.quickconnect.to",
                        "5.1.168.192.in-addr.arpa", "1.0.0.ip6.arpa"}) {
    TEST_ASSERT_TRUE_MESSAGE(dns::mayPointHome(n, strlen(n)), n);
    TEST_ASSERT_FALSE_MESSAGE(refused(Answer(n).a(n, {192, 168, 1, 5}).b, question(n), kPhone, rebindOnly()),
                              n);
  }
  for (const char* n : {"lan.example", "myhome.arpa", "notplex.direct", "plex.direct.example", "wlan.com",
                        "nas.quickconnect.to", "x.global.quickconnect.to"})
    TEST_ASSERT_FALSE_MESSAGE(dns::mayPointHome(n, strlen(n)), n);
}

static Bytes https(const std::string& target, const std::vector<std::pair<uint16_t, Bytes>>& params) {
  Bytes b = {0, 1};
  testdns::putName(b, target);
  for (const auto& p : params) {
    testdns::put16(b, p.first);
    testdns::put16(b, static_cast<uint16_t>(p.second.size()));
    b.insert(b.end(), p.second.begin(), p.second.end());
  }
  return b;
}

static void test_hints_in_https_records() {
  const dns::Query q = question("evil.example", 65);
  const auto check = [&](const Bytes& rdata, uint16_t type = 65) {
    return refused(Answer("evil.example", type).add(6, "evil.example", type, rdata).b, q, kPhone,
                   rebindOnly());
  };
  const Bytes alpn = {2, 'h', '2'}, good = {1, 1, 1, 1}, bad = {1, 1, 1, 1, 192, 168, 1, 1};
  const Bytes ula = {0xFD, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 1};
  TEST_ASSERT_FALSE(check(https("", {{1, alpn}, {4, good}})));
  TEST_ASSERT_TRUE(check(https("", {{1, alpn}, {4, bad}})));
  TEST_ASSERT_EQUAL_STRING("192.168.1.1", verdict.target);
  TEST_ASSERT_TRUE(check(https("svc.example", {{4, good}, {6, ula}}), 64));
  TEST_ASSERT_EQUAL_STRING("fd00::1", verdict.target);
  TEST_ASSERT_FALSE(check(https("", {{5, bad}})));  // another key: not an address
  Bytes cut = https("", {{4, bad}});
  cut.resize(cut.size() - 1);  // the length runs past the record: no client reads that
  TEST_ASSERT_FALSE(check(cut));
  for (const Bytes& r : {Bytes{}, Bytes{0}, Bytes{0, 1}, Bytes{0, 1, 0x3F}, Bytes{0, 1, 0, 0, 4, 0}})
    TEST_ASSERT_FALSE(check(r));
}

// ---- the reply

static void test_the_reply_answers_the_question_that_was_asked() {
  home.list = {"tracker.example"};
  dns::BlockedReplyOptions opt;
  opt.ttl = 7;
  uint8_t out[512];
  const auto expect = [&](const dns::Query& q, bool address) {
    const size_t n = dns::buildRefusedReply(q, verdict, opt, out, sizeof(out));
    dns::ResponseInfo info;
    TEST_ASSERT_TRUE(dns::inspectResponse(out, n, info));
    TEST_ASSERT_TRUE(dns::responseMatches(out, n, 0x1234, q));
    TEST_ASSERT_EQUAL(0, info.flags & (dns::flag::kAd | dns::flag::kAa | dns::flag::kTc));
    TEST_ASSERT_EQUAL(0, info.rcode);
    TEST_ASSERT_EQUAL(address ? 1 : 0, info.an);
    TEST_ASSERT_EQUAL(address ? 0 : 1, info.ns);
    TEST_ASSERT_EQUAL_UINT32(7, info.minTtl);
    TEST_ASSERT_EQUAL(1, info.ar);
    TEST_ASSERT_EQUAL(dns::kEdeBlocked, testdns::get16(out, n - 2));
  };
  TEST_ASSERT_TRUE(refused(disguised(), question(kShop)));
  expect(question(kShop, 1), true);
  expect(question(kShop, 28), true);
  expect(question(kShop, 65), false);
  // 0.0.0.0 is the device itself for a browser: that would be such an answer.
  TEST_ASSERT_TRUE(refused(Answer("evil.example").a("evil.example", {10, 0, 0, 1}).b,
                           question("evil.example"), kPhone, rebindOnly()));
  for (const uint16_t type : {1, 28, 65}) expect(question("evil.example", type), false);
}

int main(int, char**) {
  UNITY_BEGIN();
  RUN_TEST(test_a_name_that_leads_to_a_blocked_one_is_refused);
  RUN_TEST(test_the_order_of_the_records_does_not_matter);
  RUN_TEST(test_allow_rules);
  RUN_TEST(test_profile_rules_count_for_the_chain_of_their_devices_only);
  RUN_TEST(test_pauses);
  RUN_TEST(test_the_boards_own_lookups_get_everything);
  RUN_TEST(test_a_plain_answer_costs_no_question);
  RUN_TEST(test_one_cached_answer_for_devices_and_rules_that_differ);
  RUN_TEST(test_a_label_with_odd_bytes_does_not_hide_the_tracker);
  RUN_TEST(test_the_longest_target_fits);
  RUN_TEST(test_loops_and_long_chains_end);
  RUN_TEST(test_a_chain_of_the_most_expensive_names_costs_no_more_than_a_few);
  RUN_TEST(test_cut_and_random_answers_are_safe);
  RUN_TEST(test_home_addresses);
  RUN_TEST(test_a_public_name_that_points_home);
  RUN_TEST(test_no_address_at_all_is_not_the_home);
  RUN_TEST(test_names_that_may_point_home);
  RUN_TEST(test_hints_in_https_records);
  RUN_TEST(test_the_reply_answers_the_question_that_was_asked);
  return UNITY_END();
}
