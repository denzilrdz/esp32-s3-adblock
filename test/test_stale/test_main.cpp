// Old answers during an outage (RFC 8767, ARCHITECTURE.md §7.4): the real forwarder, cache, outage gate
// and answer check put together as src/tasks/dns_service.cpp does, with providers that go away and
// come back.

#include <unity.h>

#include <algorithm>
#include <map>
#include <memory>
#include <set>
#include <string>
#include <vector>

#include "cache/response_cache.h"
#include "dns/answer_check.h"
#include "dns/message.h"
#include "dns/rewrite_reply.h"
#include "fakes/capturing_logger.h"
#include "fakes/dns_builder.h"
#include "fakes/fake_clock.h"
#include "fakes/fake_random.h"
#include "fakes/fake_transport.h"
#include "upstream/forwarder.h"
#include "upstream/outage_gate.h"

using namespace testdns;
using upstream::Failure;

namespace {

constexpr uint32_t kPhone = 0x1401A8C0;  // 192.168.1.20
constexpr uint32_t kRefresh = 1000;      // token of the lookup without a client

struct Rules final : dns::IAnswerSources {
  std::set<std::string> blocked;
  uint8_t answerProfile(uint32_t) override { return 0; }
  dns::ProfileStep answerProfileStep(uint8_t, const char*, size_t) override {
    return dns::ProfileStep::kNone;
  }
  dns::ListStep answerListStep(const char* name, size_t len) override {
    return blocked.count(std::string(name, len)) ? dns::ListStep::kOwnBlock : dns::ListStep::kNone;
  }
  bool blockingOn() override { return true; }
  bool listPaused(uint32_t, uint8_t) override { return false; }
  void recordRefused(uint32_t) override {}
};

struct Reply {
  bool done = false;
  bool stale = false;
  bool refused = false;
  Bytes msg;
  uint64_t waitedMs = 0;
  uint16_t rcode() const { return get16(msg, 2) & 0xF; }
  uint16_t ede() const { return get16(msg, msg.size() - 2); }  // our OPT is the last record
  dns::ResponseInfo info() const {
    dns::ResponseInfo i;
    TEST_ASSERT_TRUE(dns::inspectResponse(msg.data(), msg.size(), i));
    return i;
  }
};

// processQuery(), processRewrite(), onAnswer() and onFailure() without the tasks and queues.
struct Board final : upstream::IForwarderSink {
  struct Waiting {
    dns::Query q, clientQ;
    dns::RewriteAnswer rewrite;
    bool rewritten = false, tcp = false;
    uint64_t sinceMs = 0;
    size_t reply = 0;
  };

  FakeClock clock;
  FakeRandom random;
  CapturingLogger log;
  Rules rules;
  FakeTransport dot1{"cf-dot", upstream::TransportKind::kDoT, true, true};
  FakeTransport dot2{"q9-dot", upstream::TransportKind::kDoT, true, true};
  FakeTransport plain{"cf-udp", upstream::TransportKind::kUdp, false, true};
  std::vector<uint64_t> memory;
  std::unique_ptr<cache::ResponseCache> cache;
  std::unique_ptr<upstream::Forwarder> fwd;
  upstream::OutageGate gate;
  std::map<uint32_t, Waiting> waiting;
  std::vector<Reply> replies;
  uint32_t nextToken = 0;
  int refreshes = 0, maxRefreshing = 0, refreshing = 0;

  explicit Board(bool allowPlain = false, uint32_t entries = 64) {
    cache::CacheConfig cc;
    cc.maxEntries = entries;
    cc.arenaBytes = 256 * 1024;
    memory.assign(cache::ResponseCache::requiredBytes(cc) / 8 + 1, 0);
    cache = std::make_unique<cache::ResponseCache>(cc, memory.data(), clock);
    upstream::ForwarderConfig fc;
    fc.allowPlainFallback = allowPlain;
    fc.health.jitterPercent = 0;
    upstream::ITransport* chain[] = {&dot1, &dot2, &plain};
    fwd = std::make_unique<upstream::Forwarder>(fc, chain, 3, clock, random, log, *this);
  }

  void internet(bool on, FakeTransport::Mode off = FakeTransport::Mode::kRefuseConnect) {
    for (FakeTransport* t : {&dot1, &dot2, &plain}) {
      t->mode = on ? FakeTransport::Mode::kAnswer : off;
      if (!on) t->close();
    }
  }
  void noteOutage() { gate.update(fwd->unreachable(upstream::OutageGate::kEvidenceMs)); }
  void pass(uint64_t ms) {
    for (const uint64_t end = clock.monotonicMs() + ms; clock.monotonicMs() < end;) {
      fwd->poll(0);
      noteOutage();
      clock.advanceMs(std::min<uint64_t>(fwd->inFlight() ? 50 : 1000, end - clock.monotonicMs()));
    }
    fwd->poll(0);
    noteOutage();
  }

  void finish(const Waiting& w, const uint8_t* msg, size_t len, bool stale, bool refused) {
    Reply& r = replies[w.reply];
    TEST_ASSERT_FALSE(r.done);  // exactly one answer for each client
    r.done = true;
    r.stale = stale;
    r.refused = refused;
    r.msg.assign(msg, msg + len);
    r.waitedMs = clock.monotonicMs() - w.sinceMs;
  }
  size_t limit(const dns::Query& q, const Waiting& w) const { return w.tcp ? 65535 : q.udpReplyLimit(); }

  // As DnsService::staleReply().
  bool staleReply(const Waiting& w) {
    uint8_t scratch[4096];
    bool stale = false;
    size_t n = cache->lookupStale(w.q, scratch, sizeof(scratch), stale);
    if (!n) return false;
    return reply(w, scratch, n, true, stale);
  }
  bool reply(const Waiting& w, const uint8_t* answer, size_t n, bool authenticated, bool stale) {
    uint8_t out[4096];
    dns::AnswerVerdict v;
    const dns::Query& cq = w.rewritten ? w.clientQ : w.q;
    if (!w.rewritten && dns::refuseAnswer(rules, w.q, kPhone, answer, n, {true, false}, v)) {
      n = dns::buildRefusedReply(w.q, v, {}, out, sizeof(out));
      finish(w, out, n, false, true);
      return true;
    }
    if (w.rewritten) {
      n = dns::buildRewriteReply(cq, w.rewrite, answer, n, limit(cq, w), out, sizeof(out), stale);
    } else {
      dns::ClientReplyOptions co;
      co.authenticatedUpstream = authenticated;
      co.sizeLimit = limit(cq, w);
      co.stale = stale;
      n = dns::finalizeForClient(answer, n, w.q, co, out, sizeof(out));
    }
    if (!n) return false;
    finish(w, out, n, stale, false);
    return true;
  }

  void onAnswer(uint32_t token, const dns::Query& q, const uint8_t* answer, size_t len,
                const dns::ResponseInfo& info, bool authenticated) override {
    if (authenticated) cache->insert(q, answer, len, info);
    if (token == kRefresh) return refreshed();
    TEST_ASSERT_TRUE(reply(waiting.at(token), answer, len, authenticated, false));
    waiting.erase(token);
  }
  void onFailure(uint32_t token, const dns::Query&, Failure why) override {
    if (token == kRefresh) return refreshed();
    const Waiting& w = waiting.at(token);
    if (why != Failure::kNoAnswer || !gate.enabled() || !staleReply(w)) {
      uint8_t out[512];
      finish(w, out,
             dns::buildErrorReply(w.rewritten ? w.clientQ : w.q, dns::Rcode::kServFail, out, sizeof(out)),
             false, false);
    }
    waiting.erase(token);
  }
  void refreshed() {
    refreshing--;
    gate.refreshDone();
  }

  // Returns the number of its reply, which may come later.
  size_t ask(const std::string& name, QueryOpts o = {}, uint16_t type = dns::kTypeA, bool tcp = false,
             const dns::RewriteAnswer* rw = nullptr) {
    const Bytes pkt = makeQuery(name, type, o);
    Waiting w;
    TEST_ASSERT_TRUE(dns::parseQuery(pkt.data(), pkt.size(), w.q) == dns::ParseStatus::kOk);
    w.tcp = tcp;
    w.sinceMs = clock.monotonicMs();
    w.reply = replies.size();
    replies.emplace_back();
    if (rw) {
      w.rewritten = true;
      w.rewrite = *rw;
      w.clientQ = w.q;
      TEST_ASSERT_TRUE(dns::rewriteTargetQuery(w.clientQ, *rw, w.q));
    } else if (rules.blocked.count(w.q.qname)) {  // dns::planQuery() decides before the cache
      uint8_t out[512];
      const size_t n = dns::buildBlockedReply(w.q, {}, out, sizeof(out));
      finish(w, out, n, false, true);
      return w.reply;
    }
    uint8_t scratch[4096];
    if (const size_t n = cache->lookup(w.q, scratch, sizeof(scratch))) {
      reply(w, scratch, n, true, false);
      return w.reply;
    }
    if (gate.open() && staleReply(w)) {
      if (gate.takeRefresh()) {
        refreshes++;
        maxRefreshing = std::max(maxRefreshing, ++refreshing);
        fwd->submit(kRefresh, w.q);
        noteOutage();
      }
      return w.reply;
    }
    const uint32_t token = nextToken++;
    waiting[token] = w;
    fwd->submit(token, w.q);
    noteOutage();
    return w.reply;
  }
  // ...and this one waits for it.
  const Reply& get(const std::string& name, QueryOpts o = {}, uint16_t type = dns::kTypeA, bool tcp = false,
                   const dns::RewriteAnswer* rw = nullptr) {
    const size_t i = ask(name, o, type, tcp, rw);
    for (int k = 0; k < 400 && !replies[i].done; k++) {
      fwd->poll(0);
      noteOutage();
      if (!replies[i].done) clock.advanceMs(20);
    }
    TEST_ASSERT_TRUE(replies[i].done);
    return replies[i];
  }
  void goDown() {  // other names, until the forwarder knows
    internet(false);
    for (int i = 0; i < 12 && !gate.open(); i++) get("other" + std::to_string(i) + ".example");
    TEST_ASSERT_TRUE(gate.open());
  }
};

QueryOpts edns(bool dnssecOk = false, uint16_t size = 1232) {
  QueryOpts o;
  o.edns = true;
  o.dnssecOk = dnssecOk;
  o.udpSize = size;
  return o;
}

Bytes cnameAnswer(const Bytes& query, const std::string& target) {
  dns::Query q;
  dns::parseQuery(query.data(), query.size(), q);
  Bytes b = ResponseBuilder(get16(query, 0), q.qname, q.qtype).build();
  Bytes rd;
  putName(rd, target);
  put16(b, 0xC00C);
  put16(b, 5);
  put16(b, 1);
  put32(b, 60);
  put16(b, static_cast<uint16_t>(rd.size()));
  b.insert(b.end(), rd.begin(), rd.end());
  b[7] = 1;
  return b;
}

}  // namespace

void setUp() {}
void tearDown() {}

static void test_the_first_lookups_of_an_outage_try_everything_first() {
  Board b;
  b.get("shop.example");
  b.pass(301 * 1000);
  b.internet(false);
  const size_t sent = b.dot1.connects + b.dot2.connects;
  const Reply& r = b.get("shop.example", edns());
  TEST_ASSERT_TRUE(b.dot1.connects + b.dot2.connects > static_cast<int>(sent));
  TEST_ASSERT_TRUE(r.stale);
  TEST_ASSERT_EQUAL(0, r.rcode());
  TEST_ASSERT_EQUAL(1, r.info().an);
  TEST_ASSERT_EQUAL_UINT32(30, r.info().minTtl);
  TEST_ASSERT_EQUAL(dns::kEdeStale, r.ede());
  TEST_ASSERT_EQUAL(2, b.get("never-seen.example").rcode());  // nothing known: as before
}

static void test_silent_providers_too() {
  Board b;
  b.get("shop.example");
  b.pass(301 * 1000);
  b.internet(false, FakeTransport::Mode::kSilent);
  const Reply& r = b.get("shop.example");
  TEST_ASSERT_TRUE(r.stale);
  TEST_ASSERT_TRUE(r.waitedMs >= 2400 && r.waitedMs <= 2600);  // the whole deadline
}

static void test_never_instead_of_an_answer_from_a_provider() {
  Board b;
  b.get("shop.example");
  b.pass(301 * 1000);
  b.dot1.mode = FakeTransport::Mode::kRefuseConnect;  // one is enough
  const Reply& r = b.get("shop.example", edns());
  TEST_ASSERT_FALSE(r.stale);
  TEST_ASSERT_EQUAL_UINT32(300, r.info().minTtl);
  TEST_ASSERT_FALSE(b.gate.open());
}

static void test_plain_dns_goes_before_old_answers() {
  Board b(true);
  b.get("shop.example");
  b.pass(301 * 1000);
  b.internet(false);
  b.plain.mode = FakeTransport::Mode::kAnswer;
  for (int i = 0; i < 8; i++) b.get("n" + std::to_string(i) + ".example");
  TEST_ASSERT_TRUE(b.fwd->plainFallbackActive());
  TEST_ASSERT_FALSE(b.gate.open());
  TEST_ASSERT_FALSE(b.get("shop.example").stale);
}

static void test_during_an_outage_nobody_waits() {
  Board b;
  b.get("shop.example");
  b.pass(301 * 1000);
  b.goDown();
  const Reply& r = b.get("shop.example");
  TEST_ASSERT_TRUE(r.stale);
  TEST_ASSERT_EQUAL(0, r.waitedMs);
  TEST_ASSERT_EQUAL(1, b.refreshes);  // and the lookup goes upstream all the same
}

// How long after the internet is back a fresh answer comes, with a device that asks every `everyMs`.
static uint64_t recovery(bool enabled, uint32_t everyMs) {
  Board b;
  b.gate.setEnabled(enabled);
  b.get("shop.example");
  b.pass(301 * 1000);
  b.internet(false);
  for (int i = 0; i < 300; i++) {
    b.ask("shop.example");
    b.pass(everyMs);
  }
  b.internet(true);
  const uint64_t back = b.clock.monotonicMs();
  for (int i = 0; i < 300; i++) {
    const size_t n = b.ask("shop.example");
    b.pass(everyMs);
    if (b.replies[n].done && !b.replies[n].stale && b.replies[n].rcode() == 0) {
      TEST_ASSERT_FALSE(b.gate.open());
      TEST_ASSERT_TRUE(b.maxRefreshing <= 1);
      return b.clock.monotonicMs() - back;
    }
  }
  TEST_FAIL_MESSAGE("never recovered");
  return 0;
}

static void test_an_outage_ends_as_soon_as_without_old_answers() {
  for (const uint32_t every : {500u, 3000u, 20000u}) {
    const uint64_t with = recovery(true, every), without = recovery(false, every);
    // The lookup that finds the internet again is answered from memory, the next one fresh.
    TEST_ASSERT_TRUE(with <= without + every);
    TEST_ASSERT_TRUE(with <= upstream::ForwarderConfig{}.outageProbeMs + 2 * every);
  }
}

static void test_what_is_known_about_the_providers_must_be_new() {
  // After a quiet night "down" says nothing about now: the lookup waits for a real try.
  Board b;
  b.get("shop.example");
  b.pass(301 * 1000);
  b.goDown();
  b.pass(upstream::OutageGate::kEvidenceMs + 1000);
  TEST_ASSERT_FALSE(b.gate.open());
  b.internet(true);
  const Reply& r = b.get("shop.example");
  TEST_ASSERT_FALSE(r.stale);
  TEST_ASSERT_EQUAL_UINT32(300, r.info().minTtl);
}

static void test_a_day_and_no_longer() {
  Board b;
  b.get("shop.example");  // for 300 s
  b.internet(false);
  b.pass((300 + 86400 - 60) * 1000ull);
  TEST_ASSERT_TRUE(b.get("shop.example").stale);
  b.pass(61 * 1000);
  TEST_ASSERT_EQUAL(2, b.get("shop.example").rcode());
}

static void test_switched_off() {
  Board b;
  b.gate.setEnabled(false);
  b.get("shop.example");
  b.pass(301 * 1000);
  b.internet(false);
  for (int i = 0; i < 8; i++) TEST_ASSERT_EQUAL(2, b.get("shop.example").rcode());
  TEST_ASSERT_FALSE(b.gate.open());
  b.gate.setEnabled(true);  // at once, with what is still in memory
  TEST_ASSERT_TRUE(b.get("shop.example").stale);
}

static void test_the_rules_of_now_decide() {
  Board b;
  b.dot1.responder = [](const Bytes& q) { return cnameAnswer(q, "x.tracker.example"); };
  b.get("shop.example");
  b.get("plain.example");
  b.pass(301 * 1000);
  b.goDown();
  TEST_ASSERT_TRUE(b.get("shop.example").stale);
  b.rules.blocked = {"x.tracker.example", "plain.example"};
  for (int i = 0; i < 2; i++) {
    const Reply& r = b.get("shop.example");
    TEST_ASSERT_TRUE(r.refused && !r.stale);
    TEST_ASSERT_TRUE(b.get("plain.example").refused);
    b.pass(upstream::OutageGate::kEvidenceMs + 1000);  // the second time after trying everything
  }
}

static void test_a_provider_that_says_servfail_or_refused_was_reached() {
  Board b;
  b.get("shop.example");
  for (const uint16_t flags : {0x8182, 0x8185}) {
    b.pass(301 * 1000);
    b.dot1.responder = b.dot2.responder = [flags](const Bytes& q) {
      return ResponseBuilder(get16(q, 0), "shop.example", dns::kTypeA, flags).build();
    };
    const Reply& r = b.get("shop.example");
    TEST_ASSERT_FALSE(r.stale);
    TEST_ASSERT_EQUAL(flags & 0xF, r.rcode());
  }
  b.internet(false);  // it says nothing about the old answer: that one is still there
  TEST_ASSERT_TRUE(b.get("shop.example").stale);
}

static void test_an_answer_too_big_is_no_outage() {
  Board b;
  b.get("big.example");
  b.pass(301 * 1000);
  b.dot1.responder = [](const Bytes& q) {
    Bytes r = FakeTransport::defaultAnswer(q);
    r.resize(upstream::Forwarder::kMaxAnswer + 100, 0);
    return r;
  };
  const Reply& r = b.get("big.example");
  TEST_ASSERT_FALSE(r.stale);
  TEST_ASSERT_EQUAL(2, r.rcode());
}

static void test_old_names_that_do_not_exist() {
  Board b;
  b.dot1.responder = [](const Bytes& q) {
    return ResponseBuilder(get16(q, 0), "no.example", dns::kTypeA, 0x8183).authoritySoa(60, 60).build();
  };
  b.get("no.example");
  b.pass(61 * 1000);
  b.goDown();
  const Reply& r = b.get("no.example", edns());
  TEST_ASSERT_TRUE(r.stale);
  TEST_ASSERT_EQUAL(3, r.rcode());
  TEST_ASSERT_EQUAL(dns::kEdeStaleNxDomain, r.ede());
  TEST_ASSERT_EQUAL_UINT32(30, r.info().negativeTtl);
}

static void test_dnssec_variants() {
  Board b;
  const Reply& fresh = b.get("shop.example", edns(true));
  TEST_ASSERT_TRUE(get16(fresh.msg, 2) & dns::flag::kAd);
  b.pass(301 * 1000);
  b.goDown();
  const Reply& r = b.get("shop.example", edns(true));
  TEST_ASSERT_TRUE(r.stale);
  TEST_ASSERT_FALSE(get16(r.msg, 2) & dns::flag::kAd);               // validated once, not now
  TEST_ASSERT_EQUAL(2, b.get("shop.example", edns(false)).rcode());  // the other variant isn't known
  QueryOpts cd = edns(true);
  cd.flags |= dns::flag::kCd;
  TEST_ASSERT_TRUE(b.get("shop.example", cd).stale);
  // An answer that was asked for with CD=1 is never kept.
  b.internet(true);
  b.pass(12000);
  b.get("unchecked.example", cd);
  b.pass(301 * 1000);
  b.goDown();
  TEST_ASSERT_EQUAL(2, b.get("unchecked.example", cd).rcode());
}

static void test_over_tcp_and_cut_for_udp() {
  Board b;
  b.dot1.responder = [](const Bytes& q) {
    return ResponseBuilder(get16(q, 0), "big.example", dns::kTypeTxt).answerTxt(60, 2000).build();
  };
  b.get("big.example", {}, dns::kTypeTxt, true);
  b.pass(61 * 1000);
  b.goDown();
  const Reply udp = b.get("big.example", edns(), dns::kTypeTxt);
  TEST_ASSERT_TRUE(udp.msg.size() <= 1232);
  TEST_ASSERT_TRUE(get16(udp.msg, 2) & dns::flag::kTc);
  const Reply tcp = b.get("big.example", edns(), dns::kTypeTxt, true);
  TEST_ASSERT_TRUE(tcp.stale);
  TEST_ASSERT_FALSE(get16(tcp.msg, 2) & dns::flag::kTc);
  TEST_ASSERT_TRUE(tcp.msg.size() > 2000);
  TEST_ASSERT_EQUAL(dns::kEdeStale, tcp.ede());
}

static void test_redirects_to_another_name() {
  Board b;
  Bytes target;
  putName(target, "target.example");
  dns::RewriteAnswer rw;
  rw.end = dns::RewriteAnswer::End::kForward;
  TEST_ASSERT_TRUE(rw.addHop(target.data(), target.size()));
  b.get("alias.example", {}, dns::kTypeA, false, &rw);
  b.pass(301 * 1000);
  b.internet(false);
  for (int i = 0; i < 6; i++) {  // first after trying everything, later at once
    const Reply& r = b.get("Alias.example", edns(), dns::kTypeA, false, &rw);
    TEST_ASSERT_TRUE(r.stale);
    TEST_ASSERT_EQUAL(2, r.info().an);  // the CNAME and the address
    TEST_ASSERT_TRUE(r.info().minTtl <= 30);
    TEST_ASSERT_EQUAL(dns::kEdeStale, r.ede());
    TEST_ASSERT_EQUAL('A', r.msg[13]);  // the question as it was spelled
  }
}

static void test_many_clients_wait_for_one_name() {
  Board b;
  b.get("shop.example");
  b.pass(301 * 1000);
  b.internet(false, FakeTransport::Mode::kSilent);
  const size_t first = b.replies.size();
  for (uint16_t i = 0; i < upstream::Forwarder::kMaxInFlight; i++) {
    QueryOpts o;
    o.id = static_cast<uint16_t>(100 + i);
    o.edns = i % 2;
    b.ask(i % 3 ? "shop.example" : "SHOP.example", o);
  }
  b.pass(5000);
  for (uint16_t i = 0; i < upstream::Forwarder::kMaxInFlight; i++) {
    const Reply& r = b.replies[first + i];
    TEST_ASSERT_TRUE(r.done && r.stale);
    TEST_ASSERT_EQUAL(100 + i, get16(r.msg, 0));
    TEST_ASSERT_EQUAL(i % 3 ? 's' : 'S', r.msg[13]);
    TEST_ASSERT_EQUAL(i % 2, r.info().ar);
  }
  TEST_ASSERT_EQUAL(0, b.fwd->inFlight());
}

static void test_only_one_lookup_without_a_client_at_a_time() {
  Board b;
  b.get("a.example");
  b.get("b.example");
  b.pass(301 * 1000);
  b.goDown();
  b.pass(upstream::ForwarderConfig{}.outageProbeMs);  // the next try is due
  b.internet(false, FakeTransport::Mode::kSilent);    // and stays out for a while
  for (int i = 0; i < 20; i++) TEST_ASSERT_TRUE(b.get(i % 2 ? "a.example" : "b.example").stale);
  TEST_ASSERT_EQUAL(1, b.fwd->inFlight());
  TEST_ASSERT_EQUAL(1, b.maxRefreshing);
  b.pass(6000);
  TEST_ASSERT_EQUAL(0, b.refreshing);  // and its turn ends
}

int main(int, char**) {
  UNITY_BEGIN();
  RUN_TEST(test_the_first_lookups_of_an_outage_try_everything_first);
  RUN_TEST(test_silent_providers_too);
  RUN_TEST(test_never_instead_of_an_answer_from_a_provider);
  RUN_TEST(test_plain_dns_goes_before_old_answers);
  RUN_TEST(test_during_an_outage_nobody_waits);
  RUN_TEST(test_an_outage_ends_as_soon_as_without_old_answers);
  RUN_TEST(test_what_is_known_about_the_providers_must_be_new);
  RUN_TEST(test_a_day_and_no_longer);
  RUN_TEST(test_switched_off);
  RUN_TEST(test_the_rules_of_now_decide);
  RUN_TEST(test_a_provider_that_says_servfail_or_refused_was_reached);
  RUN_TEST(test_an_answer_too_big_is_no_outage);
  RUN_TEST(test_old_names_that_do_not_exist);
  RUN_TEST(test_dnssec_variants);
  RUN_TEST(test_over_tcp_and_cut_for_udp);
  RUN_TEST(test_redirects_to_another_name);
  RUN_TEST(test_many_clients_wait_for_one_name);
  RUN_TEST(test_only_one_lookup_without_a_client_at_a_time);
  return UNITY_END();
}
