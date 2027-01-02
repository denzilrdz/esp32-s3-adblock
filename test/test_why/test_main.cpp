// Tests for lib/core/diag/why (GET /api/why): what the board would do with a name, which
// rule decides it, and what would decide next. The report must agree with real queries, so
// the last test compares the two over random rule sets.

#include <unity.h>

#include <cstring>
#include <map>
#include <memory>
#include <random>
#include <set>
#include <string>
#include <vector>

#include "blocklist/index.h"
#include "blocklist/matcher.h"
#include "clients/pause_timer.h"
#include "diag/why.h"
#include "fakes/dns_builder.h"
#include "fakes/heap_memory.h"
#include "family/services.h"
#include "help/help_page.h"
#include "rules/rewrites.h"
#include "rules/timed_allow.h"

using diag::QueryOutcome;
using diag::WhyLayer;

namespace {

constexpr uint64_t kNow = 5000000;

uint32_t ip(uint8_t a, uint8_t b, uint8_t c, uint8_t d) {  // network byte order
  const uint8_t bytes[4] = {a, b, c, d};
  uint32_t v;
  memcpy(&v, bytes, 4);
  return v;
}
const uint32_t kPhone = ip(192, 168, 1, 20);

// The main list, without the file format (test_blocklist has that).
struct ListedNames final : blocklist::IIndex {
  blocklist::DomainSet set{HeapMemory::get()};
  bool contains(uint64_t h) const override { return set.contains(h); }
  uint32_t count() const override { return static_cast<uint32_t>(set.size()); }
};

// Everything the policy reads, from the real parts. As dns::IPolicySources it serves queries
// (src/app/app_policy.h), as diag::IWhySources the report.
struct Board final : dns::IQueryPolicy, dns::IPolicySources, dns::IAnswerSources, diag::IWhySources {
  std::vector<std::string> allow, block;
  rules::TimedAllowTable timed;
  std::unique_ptr<rules::RewriteTable> rewrites{new rules::RewriteTable()};
  std::set<uint32_t> bans;
  clients::PauseTimer pause;
  blocklist::IndexHolder holder;
  blocklist::Matcher matcher{holder};
  dns::LocalZoneOptions zones;
  uint64_t now = kNow;
  int counted = 0;
  family::Profile profile;  // of kPhone, once it has a name
  family::Closed closed;
  bool rulesOff = false;  // the last start left the custom rules on flash
  bool profilesIncomplete = false;
  bool bansIncomplete = false;

  void setList(const std::vector<std::string>& names) {
    std::unique_ptr<ListedNames> list(new ListedNames());
    for (const auto& n : names) list->set.add(n.data(), n.size());
    list->set.finalize();
    holder.publish(std::move(list));
  }
  void allowFor(const char* d, uint32_t seconds) {
    rules::AllowClock c;
    c.nowMs = now;
    timed.apply(timed.planAdd(d, strlen(d), seconds, c), now);
    publish();
  }
  void publish() {
    blocklist::DomainSet b(HeapMemory::get()), a(HeapMemory::get());
    blocklist::PatternSet bp(HeapMemory::get()), ap(HeapMemory::get());
    const auto star = [](const std::string& d) { return d.find('*') != std::string::npos; };
    for (const auto& d : block) star(d) ? bp.add(d.data(), d.size()) : b.add(d.data(), d.size());
    for (const auto& d : allow) star(d) ? ap.add(d.data(), d.size()) : a.add(d.data(), d.size());
    timed.forEachActive([&](const char* d, size_t n) { a.add(d, n); });
    b.finalize();
    a.finalize();
    matcher.setCustom(std::move(b), std::move(a), std::move(bp), std::move(ap));
  }

  // Real queries.
  dns::Decision decide(const dns::Query& q, uint32_t c, dns::RewriteAnswer& rw) override {
    return dns::decidePolicy(*this, q, c, rw);
  }
  bool banned(uint32_t c, uint8_t& id) override {
    counted++;
    id = c == kPhone ? profile.id : 0;
    return bans.count(c) > 0;
  }
  dns::FamilyStep family(const dns::Query& q, uint8_t, dns::RewriteAnswer& rw) override {
    return family::judge(profile, closed.by, q.qname, q.qnameLen, rw);
  }
  bool rewrite(const dns::Query& q, dns::RewriteAnswer& out) override {
    return rewrites->resolve(q.qname, q.qnameLen, now, out);
  }
  bool blockingOn() override { return pause.blockingOn(now); }
  uint32_t listPausedFor = 0;
  bool listPaused(uint32_t c, uint8_t) override { return c && c == listPausedFor; }
  bool listed(const dns::Query& q, bool rulesOnly) override {
    return matcher.blocks(q.qname, q.qnameLen, rulesOnly);
  }
  void record(uint32_t, bool) override { counted++; }
  uint8_t answerProfile(uint32_t c) override { return c == kPhone ? profile.id : 0; }
  dns::ProfileStep answerProfileStep(uint8_t, const char* n, size_t len) override {
    return family::judgeTarget(profile, n, len);
  }
  dns::ListStep answerListStep(const char* n, size_t len) override { return matcher.step(n, len); }
  void recordRefused(uint32_t) override { counted++; }

  // What the upstreams say, and so the cache: "x.example" -> its CNAMEs, then this address.
  struct Leads {
    std::vector<std::string> chain;
    testdns::Bytes v4 = {93, 184, 216, 34};
  };
  std::map<std::string, Leads> internet;
  dns::AnswerChecks checks = {false, false};
  testdns::Bytes cached;
  bool look(const dns::Query& q) {
    const auto it = internet.find(q.qname);
    if (it == internet.end() || q.qtype != dns::kTypeA || q.edns.dnssecOk) return false;
    cached = testdns::ResponseBuilder(1, q.qname, q.qtype).build();
    std::string owner = q.qname;
    const auto add = [&](uint16_t type, const testdns::Bytes& rdata) {
      testdns::putName(cached, owner);
      testdns::put16(cached, type);
      testdns::put16(cached, 1);
      testdns::put32(cached, 60);
      testdns::put16(cached, static_cast<uint16_t>(rdata.size()));
      cached.insert(cached.end(), rdata.begin(), rdata.end());
      cached[7]++;
    };
    for (const std::string& next : it->second.chain) {
      testdns::Bytes name;
      testdns::putName(name, next);
      add(dns::kTypeCname, name);
      owner = next;
    }
    add(dns::kTypeA, it->second.v4);
    return true;
  }

  // The report.
  dns::ProfileStep whyTarget(const char* n, size_t len, uint32_t c, family::Explained& e) override {
    if (!profile.id || c != kPhone) return dns::ProfileStep::kNone;
    e.id = profile.id;
    memcpy(e.profile, profile.name, profile.nameLen + size_t{1});
    return family::judgeTarget(profile, n, len, &e.trace);
  }
  bool refuses(const dns::Query& q, uint32_t client, const uint8_t* answer, size_t len,
               dns::AnswerVerdict& out) override {
    return dns::refuseAnswer(*this, q, client, answer, len, checks, out);
  }
  dns::AnswerChecks whyChecks() override { return checks; }
  const uint8_t* whyAnswer(const dns::Query& q, size_t& len) override {
    if (!look(q)) return nullptr;
    len = cached.size();
    return cached.data();
  }
  bool whyBanned(uint32_t c) override { return bans.count(c) > 0; }
  dns::FamilyStep whyFamily(const dns::Query& q, uint32_t c, dns::RewriteAnswer& rw,
                            family::Explained& e) override {
    return profile.id && c == kPhone ? family::explain(profile, closed, q.qname, q.qnameLen, rw, e)
                                     : dns::FamilyStep::kNone;
  }
  void addProfile() {
    profile.id = 3;
    profile.setName("Kids", 4);
  }
  void familyRule(bool allowed, const std::string& n) { profile.addRule(allowed, n.data(), n.size()); }
  bool whyRewrite(const dns::Query& q, dns::RewriteAnswer& out, char (&rule)[diag::kWhyRuleText]) override {
    return rewrites->resolve(q.qname, q.qnameLen, now, out) &&
           rewrites->matchedBy(q.qname, q.qnameLen, now, rule, sizeof(rule));
  }
  bool whyBlockingOn() override { return pause.blockingOn(now); }
  uint32_t whyListPaused(uint32_t c) override { return c && c == listPausedFor ? 240 : 0; }
  bool whyRulesOff() override { return rulesOff; }
  bool whyProfilesIncomplete() override { return profilesIncomplete; }
  bool whyBansIncomplete() override { return bansIncomplete; }
  diag::WhyMatch whyListed(const char* name, size_t len, blocklist::MatchTrace& t) override {
    diag::WhyMatch m;
    m.result = matcher.match(name, len, &t);
    if (t.source == blocklist::MatchSource::kCustomAllow && t.offset != blocklist::MatchTrace::kNoRule)
      m.timed = timed.active(name + t.offset, len - t.offset, now, m.secondsLeft);
    return m;
  }

  QueryOutcome query(const char* name, uint32_t client) {
    dns::Query q;
    TEST_ASSERT_TRUE(dns::makeSelfQuery(name, dns::kTypeA, q));
    dns::RewriteAnswer rw;
    const dns::QueryPlan p = dns::planQuery(*this, q, client, zones, rw);
    if (p.local != dns::LocalAnswer::kNone) return QueryOutcome::kLocal;
    switch (p.action) {
      case dns::PolicyAction::kBan: return QueryOutcome::kBanned;
      case dns::PolicyAction::kPause:
      case dns::PolicyAction::kRefuse:
      case dns::PolicyAction::kBlock: return QueryOutcome::kBlocked;
      case dns::PolicyAction::kRewrite: return QueryOutcome::kRewritten;
      case dns::PolicyAction::kForward: break;
    }
    dns::AnswerVerdict v;
    if (look(q) && refuses(q, client, cached.data(), cached.size(), v)) return QueryOutcome::kBlocked;
    return QueryOutcome::kForwarded;
  }
  diag::WhyReport why(const char* name, uint32_t client = 0) {
    diag::WhyReport r;
    TEST_ASSERT_TRUE_MESSAGE(diag::explain(*this, name, client, zones, r), name);
    return r;
  }
};

struct Out {  // what CompactJson needs, as Arduino's String has it
  std::string s;
  size_t length() const { return s.size(); }
  bool reserve(size_t n) {
    s.reserve(n);
    return true;
  }
  bool concat(const char* d, size_t n) {
    s.append(d, n);
    return true;
  }
};

std::string json(const diag::WhyReport& r) {
  Out o;
  TEST_ASSERT_TRUE(diag::writeWhyJson(o, r));
  return o.s;
}

void expect(const diag::WhyVerdict& v, QueryOutcome outcome, WhyLayer layer, const char* rule) {
  TEST_ASSERT_EQUAL_STRING(diag::whyLayerName(layer), diag::whyLayerName(v.layer));
  TEST_ASSERT_EQUAL_STRING(diag::outcomeName(outcome), diag::outcomeName(v.outcome));
  TEST_ASSERT_EQUAL_STRING(rule, v.rule);
}

std::string afterAllow(const diag::WhyReport& r) {
  char buf[diag::kWhyTextMax];
  diag::describeAfterAllow(r, buf, sizeof(buf));
  return buf;
}

}  // namespace

void setUp() {}
void tearDown() {}

static void test_patterns_are_named_by_their_text() {
  Board b;
  b.setList({"ads1.example.com"});
  b.block = {"ads*.example.com", "*.com"};
  b.publish();
  auto r = b.why("x.ads1.example.com");
  expect(r.now, QueryOutcome::kBlocked, WhyLayer::kBlockRule, "ads*.example.com");
  TEST_ASSERT_TRUE(r.hasNext);  // without it, the other one
  expect(r.next, QueryOutcome::kBlocked, WhyLayer::kBlockRule, "*.com");
  b.block = {"ads*.example.com"};
  b.publish();
  r = b.why("x.ads1.example.com");
  expect(r.next, QueryOutcome::kBlocked, WhyLayer::kBlocklist, "ads1.example.com");
  b.allow = {"*ads1*"};
  b.publish();
  r = b.why("x.ads1.example.com");
  expect(r.now, QueryOutcome::kForwarded, WhyLayer::kAllowRule, "*ads1*");
  TEST_ASSERT_EQUAL_STRING("x.ads1.example.com is always allowed", afterAllow(r).c_str());
  expect(r.next, QueryOutcome::kBlocked, WhyLayer::kBlockRule, "ads*.example.com");
  TEST_ASSERT_NOT_EQUAL(std::string::npos, json(r).find("\"rule\":\"*ads1*\""));
}

static void test_blocklist_names_the_listed_parent() {
  Board b;
  b.setList({"ads.example.com"});
  const auto r = b.why("x.ads.example.com");
  expect(r.now, QueryOutcome::kBlocked, WhyLayer::kBlocklist, "ads.example.com");
  TEST_ASSERT_FALSE(r.hasNext);
  TEST_ASSERT_EQUAL_STRING(
      "{\"name\":\"x.ads.example.com\",\"client\":\"\",\"outcome\":\"blocked\",\"by\":\"blocklist\","
      "\"rule\":\"ads.example.com\",\"next\":null}",
      json(r).c_str());
}

static void test_nothing_applies() {
  Board b;
  const auto r = b.why("example.com", kPhone);
  expect(r.now, QueryOutcome::kForwarded, WhyLayer::kNone, "");
  TEST_ASSERT_FALSE(r.hasNext);
  TEST_ASSERT_NOT_NULL(strstr(json(r).c_str(), "\"client\":\"192.168.1.20\""));
}

static void test_custom_block_rule_with_the_blocklist_behind_it() {
  Board b;
  b.setList({"example.com"});
  b.block = {"ads.example.com"};
  b.publish();
  auto r = b.why("x.ads.example.com");
  expect(r.now, QueryOutcome::kBlocked, WhyLayer::kBlockRule, "ads.example.com");
  TEST_ASSERT_TRUE(r.hasNext);
  expect(r.next, QueryOutcome::kBlocked, WhyLayer::kBlocklist, "example.com");
  // Two rules of one's own: removing the first still leaves the other.
  b.block.push_back("example.com");
  b.publish();
  r = b.why("x.ads.example.com");
  expect(r.next, QueryOutcome::kBlocked, WhyLayer::kBlockRule, "example.com");
  b.setList({"other.org"});
  b.block = {"ads.example.com"};
  b.publish();
  expect(b.why("ads.example.com").next, QueryOutcome::kForwarded, WhyLayer::kNone, "");
}

static void test_permanent_allow_rule() {
  Board b;
  b.setList({"ads.example.com"});
  b.block = {"x.ads.example.com"};
  b.allow = {"example.com"};
  b.publish();
  const auto r = b.why("x.ads.example.com");
  expect(r.now, QueryOutcome::kForwarded, WhyLayer::kAllowRule, "example.com");
  expect(r.next, QueryOutcome::kBlocked, WhyLayer::kBlockRule, "x.ads.example.com");
}

static void test_timed_allow_rule() {
  Board b;
  b.setList({"ads.example.com"});
  b.allowFor("example.com", 3600);
  b.now += 90500;
  auto r = b.why("ads.example.com");
  expect(r.now, QueryOutcome::kForwarded, WhyLayer::kTimedAllow, "example.com");
  TEST_ASSERT_EQUAL_UINT32(3510, r.now.secondsLeft);
  expect(r.next, QueryOutcome::kBlocked, WhyLayer::kBlocklist, "ads.example.com");
  TEST_ASSERT_EQUAL_STRING(
      "{\"name\":\"ads.example.com\",\"client\":\"\",\"outcome\":\"forwarded\",\"by\":\"allow_until\","
      "\"rule\":\"example.com\",\"secondsLeft\":3510,\"next\":{\"outcome\":\"blocked\",\"by\":\"blocklist\","
      "\"rule\":\"ads.example.com\"}}",
      json(r).c_str());
  // Over, but still published until the next tick: queries still pass, and so says the report.
  b.now += 3600 * 1000;
  r = b.why("ads.example.com");
  expect(r.now, QueryOutcome::kForwarded, WhyLayer::kTimedAllow, "example.com");
  TEST_ASSERT_EQUAL_UINT32(0, r.now.secondsLeft);
  rules::AllowClock c;
  c.nowMs = b.now;
  TEST_ASSERT_TRUE(b.timed.tick(c).changed());
  b.publish();
  expect(b.why("ads.example.com").now, QueryOutcome::kBlocked, WhyLayer::kBlocklist, "ads.example.com");
}

static void test_banned_device() {
  Board b;
  b.setList({"ads.example.com"});
  b.bans.insert(kPhone);
  auto r = b.why("ads.example.com", kPhone);
  expect(r.now, QueryOutcome::kBanned, WhyLayer::kBan, "");
  expect(r.next, QueryOutcome::kBlocked, WhyLayer::kBlocklist, "ads.example.com");
  expect(b.why("ads.example.com", ip(192, 168, 1, 21)).now, QueryOutcome::kBlocked, WhyLayer::kBlocklist,
         "ads.example.com");
  expect(b.why("ads.example.com").now, QueryOutcome::kBlocked, WhyLayer::kBlocklist, "ads.example.com");
}

static void test_rewrite() {
  Board b;
  b.setList({"example.com"});
  TEST_ASSERT_TRUE(rules::rewriteOk(b.rewrites->add("*.example.com", "192.168.1.5", 60, b.now)));
  TEST_ASSERT_TRUE(rules::rewriteOk(b.rewrites->add("nas.lan", "192.168.1.6", 60, b.now)));
  auto r = b.why("a.b.example.com");
  expect(r.now, QueryOutcome::kRewritten, WhyLayer::kRewrite, "*.example.com");
  expect(r.next, QueryOutcome::kBlocked, WhyLayer::kBlocklist, "example.com");
  r = b.why("nas.lan");
  expect(r.now, QueryOutcome::kRewritten, WhyLayer::kRewrite, "nas.lan");
  expect(r.next, QueryOutcome::kLocal, WhyLayer::kPrivateName, "");
  b.now += 3600 * 1000;
  expect(b.why("a.b.example.com").now, QueryOutcome::kBlocked, WhyLayer::kBlocklist, "example.com");
}

static void test_paused() {
  Board b;
  b.setList({"example.com"});
  b.pause.pause(b.now, 0);
  auto r = b.why("example.com");
  expect(r.now, QueryOutcome::kForwarded, WhyLayer::kPaused, "");
  expect(r.next, QueryOutcome::kBlocked, WhyLayer::kBlocklist, "example.com");
  r = b.why("other.org");
  expect(r.now, QueryOutcome::kForwarded, WhyLayer::kPaused, "");
  expect(r.next, QueryOutcome::kForwarded, WhyLayer::kNone, "");
  expect(b.why("nas.lan").now, QueryOutcome::kLocal, WhyLayer::kPrivateName, "");
}

family::Closure closure(family::Closure::By by, int64_t until, const char* text) {
  family::Closure c;
  c.by = by;
  c.until = until;
  strcpy(c.untilText, text);
  return c;
}

static void test_the_profile_of_a_device() {
  using By = family::Closure::By;
  Board b;
  b.setList({"tiktok.com"});
  b.allow = {"tiktok.com"};
  b.publish();
  b.addProfile();
  b.profile.services = bit(family::Service::kTiktok);
  b.profile.safeSearch = true;
  static_cast<family::Closure&>(b.closed) = closure(By::kPause, 0, "");
  b.closed.other = closure(By::kBedtime, 1767333600, "07:00");
  auto r = b.why("www.tiktok.com", kPhone);
  expect(r.now, QueryOutcome::kBlocked, WhyLayer::kProfilePause, "");
  expect(r.next, QueryOutcome::kBlocked, WhyLayer::kBedtime, "");
  TEST_ASSERT_EQUAL_STRING(
      "{\"name\":\"www.tiktok.com\",\"client\":\"192.168.1.20\",\"outcome\":\"blocked\",\"by\":\"profile_"
      "pause\","
      "\"profileId\":3,\"profile\":\"Kids\",\"next\":{\"outcome\":\"blocked\",\"by\":\"bedtime\","
      "\"profileId\":3,\"profile\":\"Kids\",\"until\":1767333600,\"untilText\":\"07:00\"}}",
      json(r).c_str());
  TEST_ASSERT_EQUAL_STRING("rule set, but Kids has no internet now (paused)", afterAllow(r).c_str());
  b.closed = family::Closed{};
  static_cast<family::Closure&>(b.closed) = closure(By::kPause, 1767301200, "22:00");
  b.closed.thenBedtime = true;
  b.closed.backAt = 1767333600;
  strcpy(b.closed.backText, "07:00");
  r = b.why("www.tiktok.com", kPhone);
  TEST_ASSERT_EQUAL_STRING(
      "rule set, but Kids has no internet now (paused until 22:00, then bedtime until 07:00)",
      afterAllow(r).c_str());
  TEST_ASSERT_NOT_NULL(strstr(json(r).c_str(),
                              "\"until\":1767301200,\"untilText\":\"22:00\",\"then\":{"
                              "\"until\":1767333600,\"untilText\":\"07:00\"}"));
  b.closed = family::Closed{};
  static_cast<family::Closure&>(b.closed) = closure(By::kBedtime, 1767333600, "07:00");
  r = b.why("www.tiktok.com", kPhone);
  TEST_ASSERT_EQUAL_STRING("rule set, but Kids has no internet now (bedtime until 07:00)",
                           afterAllow(r).c_str());
  expect(r.next, QueryOutcome::kBlocked, WhyLayer::kService, "");
  b.closed = family::Closed{};
  r = b.why("www.tiktok.com", kPhone);
  expect(r.now, QueryOutcome::kBlocked, WhyLayer::kService, "");
  expect(r.next, QueryOutcome::kForwarded, WhyLayer::kAllowRule, "tiktok.com");
  TEST_ASSERT_NOT_NULL(strstr(json(r).c_str(), "\"service\":\"TikTok\""));
  TEST_ASSERT_EQUAL_STRING("rule set, but www.tiktok.com stays blocked for Kids: it belongs to TikTok",
                           afterAllow(r).c_str());
  // Another device, or none given: as for everyone.
  expect(b.why("www.tiktok.com").now, QueryOutcome::kForwarded, WhyLayer::kAllowRule, "tiktok.com");
  b.familyRule(false, "example.com");
  r = b.why("a.example.com", kPhone);
  expect(r.now, QueryOutcome::kBlocked, WhyLayer::kProfileBlock, "example.com");
  TEST_ASSERT_EQUAL_STRING("rule set, but a.example.com stays blocked for Kids by its own rule example.com",
                           afterAllow(r).c_str());
  b.familyRule(true, "a.example.com");
  r = b.why("a.example.com", kPhone);
  expect(r.now, QueryOutcome::kForwarded, WhyLayer::kProfileAllow, "a.example.com");
  expect(r.next, QueryOutcome::kBlocked, WhyLayer::kProfileBlock, "example.com");
  r = b.why("www.google.de", kPhone);
  expect(r.now, QueryOutcome::kRewritten, WhyLayer::kSafeSearch, "");
  expect(r.next, QueryOutcome::kForwarded, WhyLayer::kNone, "");
  // A rewrite for everyone also answers a name the profile allows; a ban comes first.
  b.rewrites->add("a.example.com", "192.168.1.5", 60, b.now);
  r = b.why("a.example.com", kPhone);
  expect(r.now, QueryOutcome::kRewritten, WhyLayer::kRewrite, "a.example.com");
  TEST_ASSERT_EQUAL(0, r.now.profileId);
  b.bans.insert(kPhone);
  expect(b.why("a.example.com", kPhone).now, QueryOutcome::kBanned, WhyLayer::kBan, "");
  b.bans.erase(kPhone);
  r = b.why("mask-h2.icloud.com", kPhone);
  expect(r.now, QueryOutcome::kBlocked, WhyLayer::kPrivateRelay, "");
  TEST_ASSERT_FALSE(r.hasNext);  // it comes with the profile
  TEST_ASSERT_NOT_NULL(strstr(json(r).c_str(), "\"by\":\"private_relay\",\"profileId\":3"));
  TEST_ASSERT_EQUAL_STRING(
      "rule set, but mask-h2.icloud.com stays off for Kids: iCloud Private Relay would get around its "
      "limits",
      afterAllow(r).c_str());
  b.profile.services = bit(family::Service::kFacebook) | bit(family::Service::kInstagram);
  TEST_ASSERT_EQUAL_STRING("Instagram, Facebook and Messenger", b.why("x.fbcdn.net", kPhone).now.service);
}

static void test_safe_search_of_a_name_that_is_blocked_for_everyone() {
  Board b;
  b.setList({"youtube.com"});
  b.block = {"duckduckgo.com"};
  b.publish();
  b.addProfile();
  b.profile.safeSearch = true;
  b.profile.youtube = family::YoutubeMode::kStrict;
  auto r = b.why("duckduckgo.com", kPhone);
  expect(r.now, QueryOutcome::kBlocked, WhyLayer::kBlockRule, "duckduckgo.com");
  TEST_ASSERT_EQUAL(0, r.now.profileId);
  expect(r.next, QueryOutcome::kRewritten, WhyLayer::kSafeSearch, "");
  TEST_ASSERT_EQUAL(3, r.next.profileId);
  expect(b.why("www.youtube.com", kPhone).now, QueryOutcome::kBlocked, WhyLayer::kBlocklist, "youtube.com");
  TEST_ASSERT_EQUAL(static_cast<int>(QueryOutcome::kBlocked),
                    static_cast<int>(b.query("www.youtube.com", kPhone)));
  // Allowed for everyone, or blocking is paused: safe search says what happens, nothing else.
  b.allow = {"youtube.com"};
  b.publish();
  r = b.why("www.youtube.com", kPhone);
  expect(r.now, QueryOutcome::kRewritten, WhyLayer::kSafeSearch, "");
  TEST_ASSERT_EQUAL(3, r.now.profileId);
  expect(r.next, QueryOutcome::kForwarded, WhyLayer::kAllowRule, "youtube.com");
  b.pause.pause(b.now, 0);
  expect(b.why("duckduckgo.com", kPhone).now, QueryOutcome::kRewritten, WhyLayer::kSafeSearch, "");
  b.pause.resume();
  r = b.why("lite.duckduckgo.com", kPhone);
  expect(r.now, QueryOutcome::kBlocked, WhyLayer::kSafeSearch, "");
  TEST_ASSERT_EQUAL_STRING("rule set, but lite.duckduckgo.com stays blocked for Kids: it has no safe search",
                           afterAllow(r).c_str());
  // The profile allows it itself: open, with safe search.
  b.familyRule(true, "duckduckgo.com");
  expect(b.why("duckduckgo.com", kPhone).now, QueryOutcome::kRewritten, WhyLayer::kSafeSearch, "");
}

static void test_the_owners_rewrite_beats_safe_search() {
  for (const char* target : {"0.0.0.0", "192.168.1.5"}) {
    Board b;
    b.addProfile();
    b.profile.safeSearch = true;
    b.profile.youtube = family::YoutubeMode::kStrict;
    // Another rewrite must not disturb the answer of safe search.
    b.rewrites->add("nas.home", target, 60, b.now);
    auto r = b.why("www.youtube.com", kPhone);
    expect(r.now, QueryOutcome::kRewritten, WhyLayer::kSafeSearch, "");
    TEST_ASSERT_EQUAL(static_cast<int>(QueryOutcome::kRewritten),
                      static_cast<int>(b.query("www.youtube.com", kPhone)));
    b.rewrites->add("*.youtube.com", target, 60, b.now);
    b.rewrites->add("lite.duckduckgo.com", target, 60, b.now);
    r = b.why("www.youtube.com", kPhone);
    expect(r.now, QueryOutcome::kRewritten, WhyLayer::kRewrite, "*.youtube.com");
    TEST_ASSERT_EQUAL(0, r.now.profileId);
    expect(r.next, QueryOutcome::kRewritten, WhyLayer::kSafeSearch, "");
    TEST_ASSERT_EQUAL(3, r.next.profileId);
    r = b.why("lite.duckduckgo.com", kPhone);
    expect(r.now, QueryOutcome::kRewritten, WhyLayer::kRewrite, "lite.duckduckgo.com");
    expect(r.next, QueryOutcome::kBlocked, WhyLayer::kSafeSearch, "");
    // The other limits still come first.
    b.profile.services = bit(family::Service::kYoutube);
    expect(b.why("www.youtube.com", kPhone).now, QueryOutcome::kBlocked, WhyLayer::kService, "");
  }
}

static void test_names_the_device_answers_itself() {
  Board b;
  b.setList({"use-application-dns.net", "printer.local", "nas.lan"});
  b.bans.insert(kPhone);
  for (const char* n : {"localhost", "printer.local", "use-application-dns.net", "_dns.resolver.arpa",
                        "5.1.168.192.in-addr.arpa"}) {
    const auto r = b.why(n, kPhone);  // also for a banned device
    expect(r.now, QueryOutcome::kLocal, WhyLayer::kLocalName, "");
    TEST_ASSERT_FALSE(r.hasNext);
  }
  expect(b.why("nas.lan").now, QueryOutcome::kBlocked, WhyLayer::kBlocklist, "nas.lan");
  b.block = {"tv.lan"};
  b.allow = {"nas.lan"};
  b.publish();
  expect(b.why("tv.lan").next, QueryOutcome::kLocal, WhyLayer::kPrivateName, "");
  expect(b.why("nas.lan").now, QueryOutcome::kLocal, WhyLayer::kPrivateName, "");  // allowing doesn't help
  b.zones.privateReverse = false;
  expect(b.why("nas.lan").now, QueryOutcome::kForwarded, WhyLayer::kAllowRule, "nas.lan");
}

static void test_the_devices_own_lookups() {
  Board b;
  b.setList({"example.com"});
  const auto r = b.why("example.com", ip(127, 0, 0, 1));
  expect(r.now, QueryOutcome::kForwarded, WhyLayer::kOwnLookup, "");
  TEST_ASSERT_FALSE(r.hasNext);
}

static void test_input() {
  char n[diag::kWhyNameMax + 1];
  const auto ok = [&](const std::string& in) { return diag::whyName(in.c_str(), in.size(), n, sizeof(n)); };
  const struct {
    const char *in, *want;
  } good[] = {{"ads.example.com", "ads.example.com"},
              {" ADS.Example.COM. ", "ads.example.com"},
              {"*.example.com", "example.com"},
              {"localhost", "localhost"},
              {"https://Ads.Example.com/x/y?z=1#q", "ads.example.com"},
              {" http://example.com:8080 ", "example.com"},
              {"_dns.resolver.arpa", "_dns.resolver.arpa"}};
  for (const auto& c : good) {
    TEST_ASSERT_TRUE_MESSAGE(ok(c.in), c.in);
    TEST_ASSERT_EQUAL_STRING(c.want, n);
  }
  for (const char* bad : {"", " ", ".", "*.", "a..b", "a b", "ex\"ample.com", "https://", "ftp://example.com",
                          "https://user@example.com/", "example.com/path", "example.com:80",
                          "b\xc3\xbc"
                          "cher.de"})
    TEST_ASSERT_FALSE_MESSAGE(ok(bad), bad);
  TEST_ASSERT_FALSE(ok(std::string(300, 'a')));
  // Passes as a rule, but no query can carry it.
  const std::string label = std::string(64, 'a') + ".com";
  TEST_ASSERT_TRUE(ok(label));
  Board b;
  diag::WhyReport r;
  TEST_ASSERT_FALSE(diag::explain(b, n, 0, b.zones, r));

  uint32_t client = 0;
  const auto addr = [&](const char* s) { return diag::whyClient(s, strlen(s), client); };
  TEST_ASSERT_TRUE(addr("192.168.1.20"));
  TEST_ASSERT_EQUAL_UINT32(kPhone, client);
  for (const char* bad : {"", "0.0.0.0", "8.8.8.8", "192.168.1", "192.168.1.020", "fd00::1", "192.168.1.20 "})
    TEST_ASSERT_FALSE_MESSAGE(addr(bad), bad);  // real queries from outside the LAN are dropped
}

static void test_says_that_the_custom_rules_are_off() {
  Board b;
  b.setList({"ads.example.com"});
  b.rulesOff = true;
  TEST_ASSERT_EQUAL_STRING(
      "{\"name\":\"ads.example.com\",\"client\":\"\",\"rulesOff\":true,\"outcome\":\"blocked\","
      "\"by\":\"blocklist\",\"rule\":\"ads.example.com\",\"next\":null}",
      json(b.why("ads.example.com")).c_str());
}

static void test_says_that_limits_may_be_missing() {
  Board b;
  TEST_ASSERT_NULL(strstr(json(b.why("example.com", kPhone)).c_str(), "profilesIncomplete"));
  b.profilesIncomplete = true;
  TEST_ASSERT_EQUAL_STRING(
      "{\"name\":\"example.com\",\"client\":\"\",\"profilesIncomplete\":true,\"outcome\":\"forwarded\","
      "\"by\":\"none\",\"next\":null}",
      json(b.why("example.com")).c_str());
}

static void test_says_that_a_ban_may_be_missing() {
  Board b;
  TEST_ASSERT_NULL(strstr(json(b.why("example.com", kPhone)).c_str(), "bansIncomplete"));
  b.bansIncomplete = true;
  TEST_ASSERT_EQUAL_STRING(
      "{\"name\":\"example.com\",\"client\":\"\",\"bansIncomplete\":true,\"outcome\":\"forwarded\","
      "\"by\":\"none\",\"next\":null}",
      json(b.why("example.com")).c_str());
  b.rulesOff = b.profilesIncomplete = true;
  TEST_ASSERT_NOT_NULL(
      strstr(json(b.why("example.com")).c_str(),
             "\"rulesOff\":true,\"profilesIncomplete\":true,\"bansIncomplete\":true,\"outcome\""));
}

static void test_text_after_allowing() {
  Board b;
  b.setList({"ads.example.com"});
  b.allow = {"ads.example.com"};
  b.publish();
  TEST_ASSERT_EQUAL_STRING("ads.example.com is always allowed", afterAllow(b.why("ads.example.com")).c_str());
  b.allowFor("x.ads.example.com", 5400);
  TEST_ASSERT_EQUAL_STRING(
      "x.ads.example.com is allowed for 1 h 30 min, and after that still by the rule ads.example.com",
      afterAllow(b.why("x.ads.example.com")).c_str());
  b.allow.clear();
  b.publish();
  TEST_ASSERT_EQUAL_STRING("x.ads.example.com is allowed for 1 h 30 min",
                           afterAllow(b.why("x.ads.example.com")).c_str());
  b.allowFor("x.ads.example.com", 60);
  TEST_ASSERT_EQUAL_STRING("x.ads.example.com is allowed for 1 min",
                           afterAllow(b.why("x.ads.example.com")).c_str());
  // Something stronger.
  b.pause.pause(b.now, 0);
  TEST_ASSERT_EQUAL_STRING(
      "blocking is paused for every name; without the pause: x.ads.example.com is allowed for 1 min",
      afterAllow(b.why("x.ads.example.com")).c_str());
  b.pause.resume();
  b.rewrites->add("*.ads.example.com", "192.168.1.5", 60, b.now);
  TEST_ASSERT_EQUAL_STRING("rule set, but the DNS rewrite *.ads.example.com still answers x.ads.example.com",
                           afterAllow(b.why("x.ads.example.com")).c_str());
  b.bans.insert(kPhone);
  TEST_ASSERT_EQUAL_STRING("rule set, but 192.168.1.20 is banned: every name stays blocked for it",
                           afterAllow(b.why("x.ads.example.com", kPhone)).c_str());
  b.allowFor("nas.lan", 60);
  TEST_ASSERT_EQUAL_STRING(
      "rule set, but nas.lan is a private name: this device answers that it doesn't exist",
      afterAllow(b.why("nas.lan")).c_str());
  TEST_ASSERT_EQUAL_STRING("rule set, but this device always answers printer.local itself",
                           afterAllow(b.why("printer.local")).c_str());
  // The longest names fit.
  std::string longest(253, 'a');
  longest[1] = longest[62] = longest[126] = longest[190] = '.';
  b.allow = {longest.substr(2)};
  b.publish();
  b.allowFor(longest.c_str(), 86340);
  const std::string t = afterAllow(b.why(longest.c_str()));
  TEST_ASSERT_EQUAL_STRING(longest.substr(2).c_str(), t.c_str() + t.size() - 251);
}

static void test_a_pause_of_the_device() {
  Board b;
  b.setList({"ads.example.com"});
  b.block = {"casino.example"};
  b.publish();
  b.listPausedFor = kPhone;
  auto r = b.why("ads.example.com", kPhone);
  expect(r.now, QueryOutcome::kForwarded, WhyLayer::kDevicePause, "ads.example.com");
  TEST_ASSERT_TRUE(json(r).find("\"by\":\"device_pause\",\"rule\":\"ads.example.com\",\"secondsLeft\":240") !=
                   std::string::npos);
  TEST_ASSERT_TRUE(r.hasNext);
  expect(r.next, QueryOutcome::kBlocked, WhyLayer::kBlocklist, "ads.example.com");
  // Nothing else changes: other devices, the owner's rules, a name that isn't blocked.
  expect(b.why("ads.example.com", ip(10, 0, 0, 1)).now, QueryOutcome::kBlocked, WhyLayer::kBlocklist,
         "ads.example.com");
  expect(b.why("casino.example", kPhone).now, QueryOutcome::kBlocked, WhyLayer::kBlockRule, "casino.example");
  expect(b.why("example.org", kPhone).now, QueryOutcome::kForwarded, WhyLayer::kNone, "");
}

// What the owner decides about on a request (lib/core/help): not the state of the moment.
static void test_what_holds_apart_from_pauses_bedtimes_and_bans() {
  Board b;
  b.setList({"ads.example.com"});
  b.publish();
  b.addProfile();
  b.profile.services = bit(family::Service::kYoutube);
  static_cast<family::Closure&>(b.closed) = closure(family::Closure::By::kPause, 0, "");
  b.closed.other = closure(family::Closure::By::kBedtime, 0, "");
  b.bans.insert(kPhone);
  b.pause.pause(b.now, 0);
  b.listPausedFor = kPhone;
  const rules::RuleList none(HeapMemory::get());
  help::LastingSources lasting(b);
  const auto why = [&](const char* name) {
    diag::WhyReport r;
    TEST_ASSERT_TRUE(diag::explain(lasting, name, kPhone, b.zones, r));
    return r.now;
  };
  expect(why("ads.example.com"), QueryOutcome::kBlocked, WhyLayer::kBlocklist, "ads.example.com");
  TEST_ASSERT_EQUAL(200, help::mayAllow("ads.example.com", why("ads.example.com"), &none).code);
  TEST_ASSERT_TRUE(help::isLimited(why("www.youtube.com")));
  TEST_ASSERT_EQUAL_STRING("The limits of Kids block it. Change them, then answer: try again.",
                           help::mayAllow("www.youtube.com", why("www.youtube.com"), &none).text);
  expect(why("example.org"), QueryOutcome::kForwarded, WhyLayer::kNone, "");
}

static void test_a_name_that_leads_to_a_blocked_one() {
  Board b;
  b.checks = {true, false};
  b.setList({"tracker.example"});
  auto r = b.why("metrics.shop.example");
  TEST_ASSERT_TRUE(r.noAnswer);  // nobody asked lately: the next answer may lead anywhere
  TEST_ASSERT_NOT_NULL(strstr(json(r).c_str(), "\"noAnswer\":true,\"outcome\":\"forwarded\""));
  b.internet["metrics.shop.example"].chain = {"cdn.example", "x.tracker.example"};
  r = b.why("metrics.shop.example");
  TEST_ASSERT_FALSE(r.noAnswer);
  expect(r.now, QueryOutcome::kBlocked, WhyLayer::kBlocklist, "tracker.example");
  TEST_ASSERT_EQUAL_STRING(
      "{\"name\":\"metrics.shop.example\",\"client\":\"\",\"outcome\":\"blocked\",\"by\":\"blocklist\","
      "\"rule\":\"tracker.example\",\"leadsTo\":\"x.tracker.example\",\"next\":null}",
      json(r).c_str());
  const rules::RuleList none(HeapMemory::get());
  TEST_ASSERT_EQUAL(200, help::mayAllow("metrics.shop.example", r.now, &none).code);  // and it helps:
  b.allow = {"metrics.shop.example"};
  b.publish();
  r = b.why("metrics.shop.example");
  expect(r.now, QueryOutcome::kForwarded, WhyLayer::kAllowRule, "metrics.shop.example");
  expect(r.next, QueryOutcome::kBlocked, WhyLayer::kBlocklist, "tracker.example");
  TEST_ASSERT_EQUAL_STRING("x.tracker.example", r.next.leadsTo);
  b.allow.clear();
  b.publish();
  b.listPausedFor = kPhone;
  r = b.why("metrics.shop.example", kPhone);
  expect(r.now, QueryOutcome::kForwarded, WhyLayer::kDevicePause, "");
  expect(r.next, QueryOutcome::kBlocked, WhyLayer::kBlocklist, "tracker.example");
  b.addProfile();
  b.familyRule(false, "cdn.example");
  r = b.why("metrics.shop.example", kPhone);
  expect(r.now, QueryOutcome::kBlocked, WhyLayer::kProfileBlock, "cdn.example");
  TEST_ASSERT_EQUAL_STRING("Kids", r.now.profile);
  TEST_ASSERT_TRUE(help::isLimited(r.now));
  b.allow = {"metrics.shop.example"};  // the owner's rule opens the lists, not the limits of Kids
  b.publish();
  r = b.why("metrics.shop.example", kPhone);
  expect(r.now, QueryOutcome::kBlocked, WhyLayer::kProfileBlock, "cdn.example");
  expect(r.next, QueryOutcome::kForwarded, WhyLayer::kAllowRule, "metrics.shop.example");
  TEST_ASSERT_EQUAL_STRING(
      "rule set, but metrics.shop.example stays blocked for Kids: it leads to cdn.example, and its own rule "
      "is "
      "cdn.example",
      afterAllow(r).c_str());
  expect(b.why("metrics.shop.example").now, QueryOutcome::kForwarded, WhyLayer::kAllowRule,
         "metrics.shop.example");
  b.profile = family::Profile{};
  b.addProfile();
  b.profile.services = bit(family::Service::kYoutube);
  b.internet["metrics.shop.example"].chain = {"i.ytimg.com"};
  TEST_ASSERT_EQUAL_STRING(
      "rule set, but metrics.shop.example stays blocked for Kids: it leads to i.ytimg.com, which belongs to "
      "YouTube",
      afterAllow(b.why("metrics.shop.example", kPhone)).c_str());
  b.familyRule(true, "metrics.shop.example");
  expect(b.why("metrics.shop.example", kPhone).now, QueryOutcome::kForwarded, WhyLayer::kProfileAllow,
         "metrics.shop.example");
}

static void test_a_public_name_that_points_into_the_home() {
  Board b;
  b.checks = {true, true};
  b.internet["evil.example"].v4 = {192, 168, 1, 1};
  auto r = b.why("evil.example");
  expect(r.now, QueryOutcome::kBlocked, WhyLayer::kRebind, "");
  TEST_ASSERT_FALSE(r.hasNext);
  TEST_ASSERT_NOT_NULL(strstr(json(r).c_str(), "\"by\":\"rebind\",\"leadsTo\":\"192.168.1.1\","));
  TEST_ASSERT_EQUAL_STRING("evil.example is still blocked: it points into your home network (192.168.1.1)",
                           afterAllow(r).c_str());
  const rules::RuleList none(HeapMemory::get());
  const help::Reply may = help::mayAllow("evil.example", r.now, &none);
  TEST_ASSERT_EQUAL(409, may.code);
  TEST_ASSERT_NOT_NULL(strstr(may.text, "points into your home network"));
  b.internet["ads.example"].v4 = {0, 0, 0, 0};
  r = b.why("ads.example");
  expect(r.now, QueryOutcome::kBlocked, WhyLayer::kNoAddress, "");
  TEST_ASSERT_NOT_NULL(strstr(json(r).c_str(), "\"by\":\"no_address\",\"leadsTo\":\"0.0.0.0\","));
  TEST_ASSERT_EQUAL_STRING(
      "ads.example is still blocked: the DNS provider answers with 0.0.0.0, which is no address",
      afterAllow(r).c_str());
  TEST_ASSERT_NOT_NULL(
      strstr(help::mayAllow("ads.example", r.now, &none).text, "DNS provider seems to block"));
  b.allow = {"evil.example"};
  b.publish();
  expect(b.why("evil.example").now, QueryOutcome::kForwarded, WhyLayer::kAllowRule, "evil.example");
}

// The point of the report: whatever the rules, it says what a query gets.
static void test_agrees_with_real_queries() {
  const std::vector<std::string> names = {
      "example.com",     "ads.example.com",  "x.ads.example.com", "a.x.ads.example.com", "example.org",
      "cdn.example.org", "nas.lan",          "x.nas.lan",         "localhost",           "printer.local",
      "mask.icloud.com", "www.example.com",  "home.arpa",         "db.internal",         "www.google.com",
      "www.youtube.com", "captive.apple.com"};
  std::mt19937 rng(20261230);
  const auto chance = [&](unsigned pct) { return rng() % 100 < pct; };
  int layers[diag::kWhyLayers] = {0}, led[diag::kWhyLayers] = {0};
  for (int round = 0; round < 3000; round++) {
    Board b;
    std::vector<std::string> listed = {"never.example"};
    for (const auto& n : names) {
      if (chance(25)) listed.push_back(n);
      if (chance(12)) b.block.push_back(n);
      if (chance(6)) b.allow.push_back(n);
    }
    b.setList(listed);
    b.publish();
    for (const auto& n : names)
      if (chance(6)) b.allowFor(n.c_str(), 60 + rng() % 3600);
    for (const auto& n : names) {
      const std::string d = (chance(50) ? "*." : "") + n;
      if (chance(5)) b.rewrites->add(d.c_str(), chance(50) ? "192.168.1.9" : "target.example", 60, b.now);
    }
    if (chance(50)) {
      b.addProfile();
      for (const auto& n : names) {
        if (chance(10)) b.familyRule(true, n);
        if (chance(10)) b.familyRule(false, n);
      }
      b.profile.safeSearch = chance(50);
      b.profile.youtube = static_cast<family::YoutubeMode>(rng() % 3);
      if (chance(50)) b.profile.services = bit(family::Service::kYoutube);
      const auto by = chance(50) ? family::Closure::By::kPause : family::Closure::By::kBedtime;
      if (chance(30)) static_cast<family::Closure&>(b.closed) = closure(by, 0, "");
      if (b.closed.by == family::Closure::By::kPause && chance(50))
        b.closed.other = closure(family::Closure::By::kBedtime, 0, "");
    }
    b.checks = {chance(80), chance(50)};
    for (const auto& n : names) {
      if (!chance(60)) continue;
      Board::Leads& l = b.internet[n];
      while (l.chain.size() < 3 && chance(50))
        l.chain.push_back((chance(30) ? "x." : "") + names[rng() % names.size()]);
      if (chance(15)) l.v4 = {192, 168, 1, 1};
      if (chance(5)) l.v4 = {0, 0, 0, 0};
    }
    if (chance(20)) b.pause.pause(b.now, 0);
    if (chance(40)) b.listPausedFor = kPhone;
    if (chance(30)) b.bans.insert(kPhone);
    b.zones.privateReverse = chance(80);
    b.zones.icloudPrivateRelay = chance(50);
    for (const auto& n : names)
      for (const uint32_t c : {kPhone, ip(10, 0, 0, 1), ip(127, 0, 0, 1)}) {
        const int before = b.counted;
        const auto r = b.why(n.c_str(), c);
        TEST_ASSERT_EQUAL(before, b.counted);  // changes nothing
        TEST_ASSERT_EQUAL_STRING_MESSAGE(diag::outcomeName(b.query(n.c_str(), c)),
                                         diag::outcomeName(r.now.outcome), n.c_str());
        layers[static_cast<int>(r.now.layer)]++;
        led[static_cast<int>(r.now.layer)] += r.now.leadsTo[0] != 0;
      }
    // `next` is what a query gets once the deciding rule is really gone.
    const std::string& n = names[rng() % names.size()];
    const auto r = b.why(n.c_str(), kPhone);
    if (!r.hasNext) continue;
    const auto erase = [&](std::vector<std::string>& v) {
      for (size_t i = v.size(); i-- > 0;)
        if (v[i] == r.now.rule) v.erase(v.begin() + static_cast<std::ptrdiff_t>(i));
    };
    switch (r.now.layer) {
      case WhyLayer::kBan: b.bans.erase(kPhone); break;
      case WhyLayer::kRewrite: b.rewrites->clear(); break;  // the whole layer
      case WhyLayer::kPaused: b.pause.resume(); break;
      case WhyLayer::kDevicePause: b.listPausedFor = 0; break;
      case WhyLayer::kAllowRule: erase(b.allow); break;
      case WhyLayer::kTimedAllow:
        erase(b.allow);  // the test gives a name both kinds; on the device it has one
        b.timed.apply(b.timed.planRemove(r.now.rule, strlen(r.now.rule)), b.now);
        break;
      case WhyLayer::kBedtime:
      case WhyLayer::kProfilePause: {
        const family::Closure other = b.closed.other;
        b.closed = family::Closed{};
        static_cast<family::Closure&>(b.closed) = other;
        break;
      }
      case WhyLayer::kProfileAllow:
      case WhyLayer::kProfileBlock: {
        family::Profile p;
        p.id = b.profile.id;
        p.setName("Kids", 4);
        p.safeSearch = b.profile.safeSearch;
        p.youtube = b.profile.youtube;
        p.services = b.profile.services;
        b.profile.forEachRule([&](bool allowed, const char* d, size_t len) {
          if (allowed != (r.now.layer == WhyLayer::kProfileAllow) || std::string(d, len) != r.now.rule)
            p.addRule(allowed, d, len);
        });
        b.profile = p;
        break;
      }
      case WhyLayer::kService: b.profile.services = 0; break;
      case WhyLayer::kSafeSearch:
        b.profile.safeSearch = false;
        b.profile.youtube = family::YoutubeMode::kAny;
        break;
      default: erase(b.block);
    }
    b.publish();
    const auto after = b.why(n.c_str(), kPhone);
    TEST_ASSERT_EQUAL_STRING(diag::whyLayerName(after.now.layer), diag::whyLayerName(r.next.layer));
    TEST_ASSERT_EQUAL_STRING(after.now.rule, r.next.rule);
    TEST_ASSERT_EQUAL_STRING(after.now.leadsTo, r.next.leadsTo);
    TEST_ASSERT_EQUAL_STRING(diag::outcomeName(b.query(n.c_str(), kPhone)),
                             diag::outcomeName(r.next.outcome));
  }
  for (int l = 0; l < diag::kWhyLayers; l++)
    TEST_ASSERT_TRUE_MESSAGE(layers[l] > 0, diag::whyLayerName(static_cast<WhyLayer>(l)));
  for (const WhyLayer l : {WhyLayer::kBlocklist, WhyLayer::kBlockRule, WhyLayer::kProfileBlock,
                           WhyLayer::kService, WhyLayer::kRebind, WhyLayer::kNoAddress})
    TEST_ASSERT_TRUE_MESSAGE(led[static_cast<int>(l)] > 0, diag::whyLayerName(l));
}

int main(int, char**) {
  UNITY_BEGIN();
  RUN_TEST(test_patterns_are_named_by_their_text);
  RUN_TEST(test_blocklist_names_the_listed_parent);
  RUN_TEST(test_nothing_applies);
  RUN_TEST(test_custom_block_rule_with_the_blocklist_behind_it);
  RUN_TEST(test_permanent_allow_rule);
  RUN_TEST(test_timed_allow_rule);
  RUN_TEST(test_banned_device);
  RUN_TEST(test_rewrite);
  RUN_TEST(test_paused);
  RUN_TEST(test_the_profile_of_a_device);
  RUN_TEST(test_safe_search_of_a_name_that_is_blocked_for_everyone);
  RUN_TEST(test_the_owners_rewrite_beats_safe_search);
  RUN_TEST(test_names_the_device_answers_itself);
  RUN_TEST(test_the_devices_own_lookups);
  RUN_TEST(test_input);
  RUN_TEST(test_says_that_the_custom_rules_are_off);
  RUN_TEST(test_says_that_limits_may_be_missing);
  RUN_TEST(test_says_that_a_ban_may_be_missing);
  RUN_TEST(test_text_after_allowing);
  RUN_TEST(test_a_pause_of_the_device);
  RUN_TEST(test_what_holds_apart_from_pauses_bedtimes_and_bans);
  RUN_TEST(test_a_name_that_leads_to_a_blocked_one);
  RUN_TEST(test_a_public_name_that_points_into_the_home);
  RUN_TEST(test_agrees_with_real_queries);
  return UNITY_END();
}
