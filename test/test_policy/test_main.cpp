// Tests for dns::decidePolicy (lib/core/dns/query_policy.h): the order in which bans,
// DNS rewrites, the blocking pause and the lists apply, and the device's own lookups.
// Security-relevant: a wrong order would let a banned client through or block the
// board's own update and NTP lookups.

#include <unity.h>

#include <cstring>
#include <string>
#include <vector>

#include "dns/query_policy.h"
#include "fakes/dns_builder.h"

using dns::PolicyAction;

class FakeSources final : public dns::IPolicySources {
 public:
  bool banned(uint32_t, uint8_t& id) override {
    calls.push_back("banned");
    id = profile;
    return isBanned;
  }
  dns::FamilyStep family(const dns::Query&, uint8_t id, dns::RewriteAnswer&) override {
    calls.push_back("family");
    TEST_ASSERT_EQUAL(profile, id);
    return step;
  }
  bool rewrite(const dns::Query&, dns::RewriteAnswer&) override {
    calls.push_back("rewrite");
    return hasRewrite;
  }
  bool blockingOn() override {
    calls.push_back("blockingOn");
    return !paused;
  }
  bool listPaused(uint32_t client, uint8_t id) override {
    TEST_ASSERT_EQUAL(profile, id);
    return client == pausedFor;
  }
  bool listed(const dns::Query&, bool rulesOnly) override {
    calls.push_back(rulesOnly ? "rules" : "listed");
    return (isListed && !rulesOnly) || isRule;
  }
  void record(uint32_t, bool blocked) override { recorded.push_back(blocked); }

  bool isBanned = false, hasRewrite = false, paused = false, isListed = false, isRule = false;
  uint32_t pausedFor = 0;
  uint8_t profile = 0;
  dns::FamilyStep step = dns::FamilyStep::kNone;
  std::vector<std::string> calls;
  std::vector<bool> recorded;
};

static FakeSources src;

void setUp() {
  src = FakeSources{};
}
void tearDown() {}

static uint32_t ip(uint8_t a, uint8_t b, uint8_t c, uint8_t d) {  // network byte order
  const uint8_t bytes[4] = {a, b, c, d};
  uint32_t v;
  memcpy(&v, bytes, 4);
  return v;
}

static dns::Decision decision(uint32_t client) {
  testdns::Bytes pkt = testdns::makeQuery("ads.example.com", dns::kTypeA);
  dns::Query q;
  dns::parseQuery(pkt.data(), pkt.size(), q);
  dns::RewriteAnswer rw;
  return dns::decidePolicy(src, q, client, rw);
}

static PolicyAction decide(uint32_t client) {
  return decision(client).action;
}

static const uint32_t kLan = ip(192, 168, 68, 50);

static void test_listed_name_is_blocked_and_counted() {
  src.isListed = true;
  TEST_ASSERT_EQUAL(static_cast<int>(PolicyAction::kBlock), static_cast<int>(decide(kLan)));
  TEST_ASSERT_EQUAL(1, src.recorded.size());
  TEST_ASSERT_TRUE(src.recorded[0]);
}

static void test_unlisted_name_is_forwarded() {
  TEST_ASSERT_EQUAL(static_cast<int>(PolicyAction::kForward), static_cast<int>(decide(kLan)));
  TEST_ASSERT_FALSE(src.recorded[0]);
}

static void test_ban_beats_everything() {
  src.isBanned = src.hasRewrite = src.isListed = true;
  src.paused = true;
  TEST_ASSERT_EQUAL(static_cast<int>(PolicyAction::kBan), static_cast<int>(decide(kLan)));
  TEST_ASSERT_EQUAL(1, src.calls.size());  // nothing else consulted
}

static void test_rewrite_beats_the_lists_and_applies_while_paused() {
  src.hasRewrite = src.isListed = true;
  TEST_ASSERT_EQUAL(static_cast<int>(PolicyAction::kRewrite), static_cast<int>(decide(kLan)));
  src.paused = true;
  TEST_ASSERT_EQUAL(static_cast<int>(PolicyAction::kRewrite), static_cast<int>(decide(kLan)));
  for (const std::string& c : src.calls) TEST_ASSERT_TRUE(c != "listed");
}

// The pause that somebody makes on the help page: the list only, for one device, and what the
// device gets meanwhile is soon forgotten.
static void test_a_pause_for_one_device() {
  src.pausedFor = kLan;
  src.isListed = true;
  dns::Decision d = decision(kLan);
  TEST_ASSERT_EQUAL(static_cast<int>(PolicyAction::kForward), static_cast<int>(d.action));
  TEST_ASSERT_EQUAL_UINT32(60, d.maxTtl);
  d = decision(ip(192, 168, 68, 51));
  TEST_ASSERT_EQUAL(static_cast<int>(PolicyAction::kBlock), static_cast<int>(d.action));
  TEST_ASSERT_EQUAL_UINT32(dns::kAnyTtl, d.maxTtl);
  src.isRule = true;
  TEST_ASSERT_EQUAL(static_cast<int>(PolicyAction::kBlock), static_cast<int>(decide(kLan)));
  // No limit goes.
  src.isRule = false;
  src.profile = 3;
  for (const auto step : {dns::FamilyStep::kPaused, dns::FamilyStep::kBlocked, dns::FamilyStep::kRefused,
                          dns::FamilyStep::kNoSafeSearch}) {
    src.step = step;
    TEST_ASSERT_TRUE(decide(kLan) != PolicyAction::kForward);
  }
  src.isBanned = true;
  TEST_ASSERT_EQUAL(static_cast<int>(PolicyAction::kBan), static_cast<int>(decide(kLan)));
}

static void test_the_profile_comes_after_a_ban_and_before_the_rest() {
  const auto expect = [](dns::FamilyStep step, PolicyAction action, bool blocked) {
    src.step = step;
    src.recorded.clear();
    src.calls.clear();
    TEST_ASSERT_EQUAL(static_cast<int>(action), static_cast<int>(decide(kLan)));
    TEST_ASSERT_EQUAL(1, src.recorded.size());
    TEST_ASSERT_EQUAL(blocked, src.recorded[0]);
  };
  src.profile = 3;
  src.hasRewrite = true;
  src.paused = true;  // the pause of ad blocking doesn't open a bedtime
  expect(dns::FamilyStep::kPaused, PolicyAction::kPause, true);
  expect(dns::FamilyStep::kBlocked, PolicyAction::kBlock, true);
  expect(dns::FamilyStep::kRefused, PolicyAction::kRefuse, true);
  expect(dns::FamilyStep::kAllowed, PolicyAction::kRewrite, false);
  src.hasRewrite = src.paused = false;
  src.isListed = true;
  expect(dns::FamilyStep::kAllowed, PolicyAction::kForward, false);
  expect(dns::FamilyStep::kNone, PolicyAction::kBlock, true);
  src.isBanned = true;
  src.step = dns::FamilyStep::kAllowed;
  TEST_ASSERT_EQUAL(static_cast<int>(PolicyAction::kBan), static_cast<int>(decide(kLan)));
}

// A limit never opens anything: what everybody is refused stays blocked with safe search too.
static void test_safe_search_does_not_open_what_is_blocked_for_everyone() {
  src.profile = 1;
  src.isListed = true;
  src.step = dns::FamilyStep::kRewrite;
  TEST_ASSERT_EQUAL(static_cast<int>(PolicyAction::kBlock), static_cast<int>(decide(kLan)));
  TEST_ASSERT_TRUE(src.recorded[0]);
  TEST_ASSERT_FALSE(decision(kLan).byProfile);  // the list for everyone decided
  src.paused = true;
  TEST_ASSERT_EQUAL(static_cast<int>(PolicyAction::kRewrite), static_cast<int>(decide(kLan)));
  src.paused = false;
  src.step = dns::FamilyStep::kRewriteAllowed;  // the profile has an allow rule for it
  TEST_ASSERT_EQUAL(static_cast<int>(PolicyAction::kRewrite), static_cast<int>(decide(kLan)));
  TEST_ASSERT_TRUE(decision(kLan).byProfile);
}

// The owner's own choice, wherever it leads: 0.0.0.0 must not be opened by a limit.
static void test_a_rewrite_for_everyone_beats_safe_search_but_no_other_limit() {
  using dns::FamilyStep;
  src.profile = 1;
  for (const FamilyStep s : {FamilyStep::kRewrite, FamilyStep::kRewriteAllowed, FamilyStep::kNoSafeSearch}) {
    src.step = s;
    src.hasRewrite = true;
    for (const bool listed : {false, true}) {
      src.isListed = listed;
      const dns::Decision d = decision(kLan);
      TEST_ASSERT_EQUAL(static_cast<int>(PolicyAction::kRewrite), static_cast<int>(d.action));
      TEST_ASSERT_FALSE(d.byProfile);
      TEST_ASSERT_EQUAL_UINT32(60, d.maxTtl);
    }
    src.hasRewrite = src.isListed = false;
    for (const bool paused : {false, true}) {  // that is for ads
      src.paused = paused;
      TEST_ASSERT_TRUE(decision(kLan).byProfile);
      TEST_ASSERT_EQUAL(
          static_cast<int>(s == FamilyStep::kNoSafeSearch ? PolicyAction::kBlock : PolicyAction::kRewrite),
          static_cast<int>(decide(kLan)));
    }
    src.paused = false;
  }
  src.hasRewrite = true;
  for (const FamilyStep s : {FamilyStep::kPaused, FamilyStep::kBlocked, FamilyStep::kRefused}) {
    src.step = s;
    TEST_ASSERT_TRUE(decision(kLan).byProfile);
    TEST_ASSERT_NOT_EQUAL(static_cast<int>(PolicyAction::kRewrite), static_cast<int>(decide(kLan)));
  }
}

static void test_a_device_without_a_profile_costs_no_question() {
  src.step = dns::FamilyStep::kBlocked;  // never asked
  const dns::Decision d = decision(kLan);
  TEST_ASSERT_EQUAL(static_cast<int>(PolicyAction::kForward), static_cast<int>(d.action));
  TEST_ASSERT_FALSE(d.byProfile);
  TEST_ASSERT_EQUAL_UINT32(dns::kAnyTtl, d.maxTtl);
  const std::vector<std::string> asBefore = {"banned", "rewrite", "blockingOn", "listed"};
  TEST_ASSERT_TRUE(src.calls == asBefore);
}

static void test_a_device_with_a_profile_keeps_every_answer_for_a_minute_at_most() {
  using dns::FamilyStep;
  src.profile = 1;
  for (const FamilyStep s : {FamilyStep::kNone, FamilyStep::kPaused, FamilyStep::kAllowed,
                             FamilyStep::kBlocked, FamilyStep::kRewrite}) {
    src.step = s;
    TEST_ASSERT_EQUAL_UINT32(60, decision(kLan).maxTtl);
    TEST_ASSERT_EQUAL(s != FamilyStep::kNone && s != FamilyStep::kAllowed, decision(kLan).byProfile);
  }
  src.step = FamilyStep::kPaused;
  TEST_ASSERT_EQUAL_UINT32(10, dns::blockedReplyTtl(decision(kLan), 3600));
  TEST_ASSERT_EQUAL_UINT32(10, dns::blockedReplyTtl(decision(kLan), 0));
  src.step = FamilyStep::kNone;
  src.isListed = true;  // the list for everyone
  TEST_ASSERT_FALSE(decision(kLan).byProfile);
  TEST_ASSERT_EQUAL_UINT32(60, dns::blockedReplyTtl(decision(kLan), 3600));
  TEST_ASSERT_EQUAL_UINT32(10, dns::blockedReplyTtl(decision(kLan), 10));
  src.profile = 0;
  TEST_ASSERT_EQUAL_UINT32(3600, dns::blockedReplyTtl(decision(kLan), 3600));
}

static void test_pause_lets_listed_names_through() {
  src.isListed = true;
  src.paused = true;
  TEST_ASSERT_EQUAL(static_cast<int>(PolicyAction::kForward), static_cast<int>(decide(kLan)));
  TEST_ASSERT_FALSE(src.recorded[0]);
}

static void test_the_devices_own_lookups_skip_everything() {
  // The board's own lookups (NTP, blocklist download, upstream test) must never be
  // blocked, banned or rewritten, whatever a list contains.
  src.isBanned = src.hasRewrite = src.isListed = true;
  TEST_ASSERT_EQUAL(static_cast<int>(PolicyAction::kForward), static_cast<int>(decide(ip(127, 0, 0, 1))));
  TEST_ASSERT_EQUAL(static_cast<int>(PolicyAction::kForward), static_cast<int>(decide(ip(127, 9, 9, 9))));
  TEST_ASSERT_EQUAL(0, src.calls.size());
  TEST_ASSERT_EQUAL(0, src.recorded.size());
  // ...but only loopback: 128.x and a LAN address ending in 127 are ordinary clients.
  TEST_ASSERT_EQUAL(static_cast<int>(PolicyAction::kBan), static_cast<int>(decide(ip(192, 168, 1, 127))));
}

// ---------------------------------------------------------------------------
// planQuery(): local zones, then the policy, then private names nothing else claimed

class FakePolicy final : public dns::IQueryPolicy {
 public:
  dns::Decision decide(const dns::Query& q, uint32_t client, dns::RewriteAnswer& rw) override {
    return dns::decidePolicy(src, q, client, rw);
  }
  bool refuses(const dns::Query&, uint32_t, const uint8_t*, size_t, dns::AnswerVerdict&) override {
    return false;
  }
};

static void assertPlan(dns::LocalAnswer local, PolicyAction action, const char* name, uint32_t client,
                       const dns::LocalZoneOptions& opt = {}, uint16_t qtype = dns::kTypeA,
                       bool dnssecOk = false) {
  testdns::QueryOpts qo;
  qo.edns = qo.dnssecOk = dnssecOk;
  testdns::Bytes pkt = testdns::makeQuery(name, qtype, qo);
  dns::Query q;
  dns::parseQuery(pkt.data(), pkt.size(), q);
  dns::RewriteAnswer rw;
  FakePolicy policy;
  const dns::QueryPlan p = dns::planQuery(policy, q, client, opt, rw);
  TEST_ASSERT_EQUAL_MESSAGE(static_cast<int>(local), static_cast<int>(p.local), name);
  TEST_ASSERT_EQUAL_MESSAGE(static_cast<int>(action), static_cast<int>(p.action), name);
}

static void test_private_names_are_answered_locally() {
  for (const char* n : {"nas.lan", "NAS.Lan", "db.internal", "printer.home.arpa"})
    assertPlan(dns::LocalAnswer::kNxDomain, PolicyAction::kForward, n, kLan);
  assertPlan(dns::LocalAnswer::kNone, PolicyAction::kForward, "lan.example.com", kLan);
  src.paused = true;  // pausing the blocker doesn't start leaking them
  assertPlan(dns::LocalAnswer::kNxDomain, PolicyAction::kForward, "nas.lan", kLan);
  dns::LocalZoneOptions off;
  off.privateReverse = false;
  assertPlan(dns::LocalAnswer::kNone, PolicyAction::kForward, "nas.lan", kLan, off);
}

static void test_rewrites_bans_and_lists_beat_private_names() {
  src.isListed = true;
  assertPlan(dns::LocalAnswer::kNone, PolicyAction::kBlock, "nas.lan", kLan);
  src.hasRewrite = true;
  assertPlan(dns::LocalAnswer::kNone, PolicyAction::kRewrite, "nas.lan", kLan);
  src.isBanned = true;
  assertPlan(dns::LocalAnswer::kNone, PolicyAction::kBan, "nas.lan", kLan);
}

static void test_only_the_home_arpa_ds_proof_is_forwarded() {
  // RFC 8375 §4 item 4.B: DS with DO for the apex gets the real answer (the proof that the
  // delegation is insecure); everything else stays local.
  const dns::LocalAnswer nx = dns::LocalAnswer::kNxDomain, none = dns::LocalAnswer::kNone;
  const PolicyAction fwd = PolicyAction::kForward;
  assertPlan(none, fwd, "home.arpa", kLan, {}, dns::kTypeDs, true);
  assertPlan(none, fwd, "Home.ARPA", kLan, {}, dns::kTypeDs, true);
  assertPlan(nx, fwd, "home.arpa", kLan, {}, dns::kTypeDs, false);  // no DO: not the exception
  assertPlan(nx, fwd, "x.home.arpa", kLan, {}, dns::kTypeDs, true);
  assertPlan(nx, fwd, "home.arpa", kLan, {}, dns::kTypeA, true);
  assertPlan(nx, fwd, "home.arpa", kLan, {}, dns::kTypeNs, true);
  assertPlan(nx, fwd, "lan", kLan, {}, dns::kTypeDs, true);
  assertPlan(nx, fwd, "internal", kLan, {}, dns::kTypeDs, true);
  src.isBanned = true;
  assertPlan(none, PolicyAction::kBan, "home.arpa", kLan, {}, dns::kTypeDs, true);
}

static void test_always_local_names_skip_the_policy() {
  src.isBanned = src.hasRewrite = src.isListed = true;
  assertPlan(dns::LocalAnswer::kNoData, PolicyAction::kForward, "_dns.resolver.arpa", kLan);
  assertPlan(dns::LocalAnswer::kLocalhost, PolicyAction::kForward, "localhost", kLan);
  assertPlan(dns::LocalAnswer::kNxDomain, PolicyAction::kForward, "printer.local", kLan);
  TEST_ASSERT_EQUAL(0, src.calls.size());
}

static void test_the_devices_own_private_lookups_do_not_leak_either() {
  assertPlan(dns::LocalAnswer::kNxDomain, PolicyAction::kForward, "nas.lan", ip(127, 0, 0, 1));
  for (const char* n : {"pool.ntp.org", "denzilrdz.github.io", "example.com"})  // what the firmware looks up
    assertPlan(dns::LocalAnswer::kNone, PolicyAction::kForward, n, ip(127, 0, 0, 1));
}

int main(int, char**) {
  UNITY_BEGIN();
  RUN_TEST(test_listed_name_is_blocked_and_counted);
  RUN_TEST(test_unlisted_name_is_forwarded);
  RUN_TEST(test_ban_beats_everything);
  RUN_TEST(test_rewrite_beats_the_lists_and_applies_while_paused);
  RUN_TEST(test_a_pause_for_one_device);
  RUN_TEST(test_the_profile_comes_after_a_ban_and_before_the_rest);
  RUN_TEST(test_safe_search_does_not_open_what_is_blocked_for_everyone);
  RUN_TEST(test_a_rewrite_for_everyone_beats_safe_search_but_no_other_limit);
  RUN_TEST(test_a_device_without_a_profile_costs_no_question);
  RUN_TEST(test_a_device_with_a_profile_keeps_every_answer_for_a_minute_at_most);
  RUN_TEST(test_pause_lets_listed_names_through);
  RUN_TEST(test_the_devices_own_lookups_skip_everything);
  RUN_TEST(test_private_names_are_answered_locally);
  RUN_TEST(test_rewrites_bans_and_lists_beat_private_names);
  RUN_TEST(test_only_the_home_arpa_ds_proof_is_forwarded);
  RUN_TEST(test_always_local_names_skip_the_policy);
  RUN_TEST(test_the_devices_own_private_lookups_do_not_leak_either);
  return UNITY_END();
}
