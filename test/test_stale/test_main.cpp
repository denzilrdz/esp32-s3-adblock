// Old answers during an outage (RFC 8767, ARCHITECTURE.md §7.4): the real forwarder, cache, outage gate,
// answer check and reply builder put together as src/tasks/dns_service.cpp does, with providers that go
// away and come back.

#include <unity.h>

#include <algorithm>
#include <deque>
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

// processQuery(), processRewrite(), onAnswer(), onFailure() and a turn of upstreamLoop(), in one task.
struct Board final : upstream::IForwarderSink {
  struct Waiting {
    dns::Query q, clientQ;
    dns::RewriteAnswer rewrite;
    bool rewritten = false, tcp = false, answered = false;
    uint64_t sinceMs = 0;
    size_t reply = 0;
  };

  FakeClock clock;
  FakeRandom random;
  CapturingLogger log;
  Rules rules;
  FakeTransport dot1{"cf-dot", upstream::TransportKind::kDoT, true, true};
  FakeTransport dot2{"q9-dot", upstream::TransportKind::kDoT, true, true};
  FakeTransport doh{"cf-doh", upstream::TransportKind::kDoH, true, false};
  FakeTransport plain{"cf-udp", upstream::TransportKind::kUdp, false, true};
  std::vector<upstream::ITransport*> chain;
  std::vector<uint64_t> memory;
  std::unique_ptr<cache::ResponseCache> cache;
  std::unique_ptr<upstream::Forwarder> fwd;
  upstream::OutageGate gate;
  std::map<uint32_t, Waiting> waiting;
  std::vector<Reply> replies;
  std::deque<uint32_t> queue;      // upQ_
  std::function<void()> arrivals;  // what came in while the forwarder was busy
  uint32_t nextToken = 0;
  int background = 0;       // sent on though the client had its answer
  uint64_t freshSince = 0;  // when a provider first answered since this was 0

  explicit Board(bool allowPlain = false, std::vector<upstream::ITransport*> upstreams = {},
                 bool checks = true) {
    cache::CacheConfig cc;
    cc.maxEntries = 64;
    cc.arenaBytes = 256 * 1024;
    memory.assign(cache::ResponseCache::requiredBytes(cc) / 8 + 1, 0);
    cache = std::make_unique<cache::ResponseCache>(cc, memory.data(), clock);
    upstream::ForwarderConfig fc;
    fc.allowPlainFallback = allowPlain;
    fc.health.jitterPercent = 0;
    if (!checks) fc.outageCheckMs = UINT32_MAX;
    chain = upstreams.empty() ? std::vector<upstream::ITransport*>{&dot1, &dot2, &plain} : upstreams;
    fwd = std::make_unique<upstream::Forwarder>(fc, chain.data(), chain.size(), clock, random, log, *this);
  }

  void internet(bool on, FakeTransport::Mode off = FakeTransport::Mode::kRefuseConnect) {
    for (FakeTransport* t : {&dot1, &dot2, &doh, &plain}) {
      t->mode = on ? FakeTransport::Mode::kAnswer : off;
      if (!on) t->close();
    }
  }
  void noteOutage() {
    if (arrivals) arrivals();
    gate.update(fwd->unreachable());
  }
  void turn() {
    const uint64_t begun = clock.monotonicMs();
    for (int i = 0; i < 8 && !queue.empty(); i++) {
      const uint32_t token = queue.front();
      queue.pop_front();
      const Waiting& w = waiting.at(token);
      const auto age = static_cast<uint32_t>(clock.monotonicMs() - w.sinceMs);
      if (!fwd->submit(token, w.q, age)) onFailure(token, w.q, Failure::kNoAnswer);
      noteOutage();
      if (clock.monotonicMs() - begun >= 20) break;
    }
    fwd->poll(0);
    noteOutage();
  }
  void pass(uint64_t ms) {
    for (const uint64_t end = clock.monotonicMs() + ms; clock.monotonicMs() < end;) {
      turn();
      if (clock.monotonicMs() >= end) break;
      clock.advanceMs(std::min<uint64_t>(fwd->inFlight() ? 50 : 1000, end - clock.monotonicMs()));
    }
    turn();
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
  size_t staleReply(const Waiting& w) {
    uint8_t scratch[4096];
    bool stale = false;
    const size_t n = cache->lookupStale(w.q, scratch, sizeof(scratch), stale);
    return n ? reply(w, scratch, n, true, stale) : 0;
  }
  size_t reply(const Waiting& w, const uint8_t* answer, size_t n, bool authenticated, bool stale) {
    uint8_t out[4096];
    dns::AnswerVerdict v;
    if (!w.rewritten && dns::refuseAnswer(rules, w.q, kPhone, answer, n, {true, false}, v)) {
      n = dns::buildRefusedReply(w.q, v, {}, out, sizeof(out));
      finish(w, out, n, false, true);
      return n;
    }
    dns::ClientReplyOptions co;
    co.authenticatedUpstream = authenticated;
    co.sizeLimit = limit(w.rewritten ? w.clientQ : w.q, w);
    co.stale = stale;
    n = dns::buildStoredReply(w.q, w.rewritten ? &w.clientQ : nullptr, &w.rewrite, answer, n, co, out,
                              sizeof(out));
    if (n) finish(w, out, n, stale, false);
    return n;
  }
  size_t servfail(const Waiting& w) {
    uint8_t out[512];
    const size_t n =
        dns::buildErrorReply(w.rewritten ? w.clientQ : w.q, dns::Rcode::kServFail, out, sizeof(out));
    finish(w, out, n, false, false);
    return n;
  }

  void onAnswer(uint32_t token, const dns::Query& q, const uint8_t* answer, size_t len,
                const dns::ResponseInfo& info, bool authenticated) override {
    if (authenticated) cache->insert(q, answer, len, info);
    if (!freshSince) freshSince = clock.monotonicMs();
    const Waiting& w = waiting.at(token);
    if (!w.answered) TEST_ASSERT_TRUE(reply(w, answer, len, authenticated, false));
    waiting.erase(token);
  }
  void onFailure(uint32_t token, const dns::Query&, Failure why) override {
    const Waiting& w = waiting.at(token);
    if (!w.answered) gate.onFailure(why, [&] { return staleReply(w); }, [&] { return servfail(w); });
    waiting.erase(token);
  }
  // As DnsService::forward().
  bool send(Waiting w, bool answered) {
    if (waiting.size() >= upstream::Forwarder::kMaxInFlight) return false;
    w.answered = answered;
    background += answered;
    waiting[nextToken] = w;
    queue.push_back(nextToken++);
    return true;
  }

  // Returns the number of its reply, which may come later.
  size_t ask(const std::string& name, QueryOpts o = {}, uint16_t type = dns::kTypeA, bool tcp = false,
             const dns::RewriteAnswer* rw = nullptr, uint64_t at = 0) {
    const Bytes pkt = makeQuery(name, type, o);
    Waiting w;
    TEST_ASSERT_TRUE(dns::parseQuery(pkt.data(), pkt.size(), w.q) == dns::ParseStatus::kOk);
    w.tcp = tcp;
    w.sinceMs = at ? at : clock.monotonicMs();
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
    gate.onMiss([&] { return staleReply(w); }, [&](bool answered) { return send(w, answered); },
                [&] { return servfail(w); });
    return w.reply;
  }
  // ...and this one waits for it.
  const Reply& get(const std::string& name, QueryOpts o = {}, uint16_t type = dns::kTypeA, bool tcp = false,
                   const dns::RewriteAnswer* rw = nullptr) {
    const size_t i = ask(name, o, type, tcp, rw);
    for (int k = 0; k < 400 && !replies[i].done; k++) {
      turn();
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
  TEST_ASSERT_EQUAL(1, b.background);  // and the lookup goes upstream all the same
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
  b.pass(2 * upstream::OutageDetector::kEvidenceMs + 1000);  // the checks of our own end 30 s after it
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
    b.pass(upstream::OutageDetector::kEvidenceMs + 1000);  // the second time after trying everything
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

// ---- With the real times: a connect into nothing takes 1 s (TlsStream), a handshake 0.3 to 1.5 s, and
// what comes in meanwhile waits.

struct Rnd {
  uint32_t s;
  uint32_t operator()(uint32_t n) { return (s = s * 1103515245u + 12345u) / 65536u % n; }
};

struct Lookup {
  uint64_t at;
  std::string name;  // "x...": its own server is dead
};

struct House {
  enum class Cut { kNothingComesBack, kNoRoute };
  std::vector<std::unique_ptr<FakeTransport>> t;
  std::unique_ptr<Board> b;
  std::vector<Lookup> plan;
  std::vector<size_t> asked;  // replies of the plan
  uint64_t start = 0;
  uint32_t handshakeMs = 400;
  bool up = true, plainUp = true, deadNames = false;  // `up`: for the encrypted ones
  Cut how = Cut::kNothingComesBack;

  // "t" DoT, "h" DoH, "u" plain, as in config::buildChain().
  House(const char* kinds, bool allowPlain, bool enabled, bool checks) {
    std::vector<upstream::ITransport*> chain;
    for (const char* k = kinds; *k; k++) {
      const auto kind = *k == 't'   ? upstream::TransportKind::kDoT
                        : *k == 'h' ? upstream::TransportKind::kDoH
                                    : upstream::TransportKind::kUdp;
      t.push_back(std::make_unique<FakeTransport>(k, kind, *k != 'u', *k != 'h'));
      if (*k != 'u')
        t.back()->onConnect = [this] {
          b->clock.advanceMs(up ? handshakeMs : how == Cut::kNoRoute ? 5 : 1000);
        };
      t.back()->responder = [this](const Bytes& q) {
        dns::Query p;
        dns::parseQuery(q.data(), q.size(), p);
        return deadNames && p.qname[0] == 'x' ? Bytes{} : FakeTransport::defaultAnswer(q);
      };
      chain.push_back(t.back().get());
    }
    b = std::make_unique<Board>(allowPlain, chain, checks);
    b->gate.setEnabled(enabled);
  }
  // Known, and expired a minute ago.
  void know(const std::vector<std::string>& names) {
    for (const auto& n : names) b->get(n);
    b->pass(360 * 1000);
    deadNames = true;
  }
  void internet(bool on) { internet(on, on); }
  void internet(bool encrypted, bool plain) {
    up = encrypted;
    plainUp = plain;
    modes();
  }
  // An open connection stays open and silent, a new one fails.
  void modes() {
    for (auto& x : t) {
      const bool udp = x->kind() == upstream::TransportKind::kUdp;
      x->mode = (udp ? plainUp : up)    ? FakeTransport::Mode::kAnswer
                : x->connected() || udp ? FakeTransport::Mode::kSilent
                                        : FakeTransport::Mode::kRefuseConnect;
    }
  }
  template <typename Done>
  uint64_t run(const std::vector<Lookup>& lookups, uint64_t ms, Done done) {
    plan = lookups;
    asked.clear();
    start = b->clock.monotonicMs();
    b->arrivals = [this] {
      while (asked.size() < plan.size() && start + plan[asked.size()].at <= b->clock.monotonicMs()) {
        const Lookup& l = plan[asked.size()];
        asked.push_back(b->ask(l.name, {}, dns::kTypeA, false, nullptr, start + l.at));
      }
    };
    while (b->clock.monotonicMs() < start + ms && !done()) {
      modes();
      b->turn();
      b->clock.advanceMs(b->fwd->inFlight() || !b->queue.empty() ? 10 : 50);
    }
    b->arrivals = nullptr;
    return b->clock.monotonicMs() - start;
  }
  const Reply& reply(size_t i) const { return b->replies[asked[i]]; }
  bool fresh(size_t i) const { return reply(i).done && !reply(i).stale && reply(i).rcode() == 0; }
};

const std::vector<std::string> kHouse = {"a.example",  "b.example",  "c.example",  "d.example",
                                         "x1.example", "x2.example", "x3.example", "x4.example"};

std::vector<Lookup> lookups(Rnd& rnd, uint32_t everyMs, unsigned deadPercent, uint64_t ms) {
  std::vector<Lookup> v;
  for (uint64_t at = rnd(everyMs); at < ms; at += everyMs / 2 + rnd(everyMs))
    v.push_back({at, kHouse[(rnd(100) < deadPercent ? 4 : 0) + rnd(4)]});
  return v;
}

struct Recovery {
  uint64_t over = 0;      // no old answers at once any more
  uint64_t client = 0;    // a client has a fresh answer
  unsigned notFresh = 0;  // in the minute after that, for names that are alive
};

// The same house and the same lookups, with old answers and without.
enum class Back { kAllNoFallback, kAll, kEncrypted, kPlain };
Recovery recover(bool enabled, bool checks, const char* kinds, uint32_t seed,
                 Back what = Back::kAllNoFallback) {
  Rnd rnd{seed};
  const uint32_t everyMs = (const uint32_t[]){300, 1000, 3000, 10000}[rnd(4)];
  const unsigned deadPercent = (const unsigned[]){0, 25, 50, 75, 90}[rnd(5)];
  House h(kinds, what != Back::kAllNoFallback, enabled, checks);
  h.handshakeMs = 300 + rnd(1200);
  h.how = rnd(4) ? House::Cut::kNothingComesBack : House::Cut::kNoRoute;
  h.know(kHouse);
  const uint64_t outage = 20000 + rnd(60000);
  const auto during = lookups(rnd, everyMs, deadPercent, outage);
  const auto after = lookups(rnd, everyMs, deadPercent, 400000);
  const auto later = lookups(rnd, everyMs, deadPercent, 60000);
  h.internet(false);
  h.run(during, outage, [] { return false; });
  h.internet(what != Back::kPlain, what != Back::kEncrypted);
  Recovery r;
  const uint64_t back = h.b->clock.monotonicMs();
  h.run(after, 400000, [&] {
    const uint64_t now = h.b->clock.monotonicMs() - back;
    if (!r.over && !h.b->gate.open()) r.over = now + 1;
    for (size_t i = 0; i < h.asked.size() && !r.client; i++)
      if (h.fresh(i)) r.client = now;
    return r.over && r.client;
  });
  // Without old answers it can take longer than this: only lookups try the providers then.
  TEST_ASSERT_TRUE(!checks || (r.over && r.client));
  if (!r.over) r.over = 400000;
  if (!r.client) r.client = 400000;
  h.run(later, 70000, [] { return false; });
  for (size_t i = 0; i < later.size(); i++)
    if (later[i].name[0] != 'x' && !h.fresh(i)) r.notFresh++;
  return r;
}

static void test_an_outage_ends_as_soon_whatever_is_asked() {
  // Without old answers the one lookup that comes at the right moment finds it. With them the worst is a
  // check of our own that has just begun to fail (1 s), and the next one 3 s later.
  constexpr uint64_t kMarginMs = 4000;
  constexpr uint64_t kLongestMs = 8000;  // whatever luck the other house had: that, and two handshakes
  unsigned with = 0, without = 0;
  for (const char* kinds : {"tu", "ttu", "tttu", "tttthhuu"})
    for (uint32_t seed = 1; seed <= 25; seed++) {
      // Off: as the firmware was before, without checks of its own.
      const Recovery on = recover(true, true, kinds, seed * 7919),
                     off = recover(false, false, kinds, seed * 7919);
      char what[120];
      snprintf(what, sizeof(what), "%s, seed %u: %u ms, without old answers %u ms", kinds,
               static_cast<unsigned>(seed), static_cast<unsigned>(on.over),
               static_cast<unsigned>(off.client));
      // From then on every lookup waits for a provider again.
      TEST_ASSERT_TRUE_MESSAGE(on.over <= off.client + kMarginMs && on.over <= kLongestMs, what);
      with += on.notFresh;
      without += off.notFresh;
    }
  TEST_ASSERT_TRUE(with <= without + 2);  // and it is no worse than before
}

// The checks would hide it if fewer lookups went upstream during an outage: without them it ends with the
// same lookup as without old answers.
static void test_every_lookup_still_looks_for_the_internet() {
  for (const char* kinds : {"tu", "ttu", "tttu"})
    for (uint32_t seed = 1; seed <= 25; seed++) {
      const Recovery on = recover(true, false, kinds, seed * 7919),
                     off = recover(false, false, kinds, seed * 7919);
      char what[120];
      snprintf(what, sizeof(what), "%s, seed %u: %u ms, without old answers %u ms", kinds,
               static_cast<unsigned>(seed), static_cast<unsigned>(on.over),
               static_cast<unsigned>(off.client));
      TEST_ASSERT_TRUE_MESSAGE(on.over <= off.client + 10, what);
    }
}

// With the fallback to plain DNS: both come back, only encrypted DNS, or only plain DNS.
static void test_an_outage_ends_as_soon_with_plain_dns() {
  for (const Back what : {Back::kAll, Back::kEncrypted, Back::kPlain})
    for (const char* kinds : {"tu", "ttu", "tttu", "tttthhuu"}) {
      // So many dead ones in turn that either house may need minutes, by luck, until plain DNS is in use.
      if (what == Back::kPlain && strlen(kinds) > 4) continue;
      for (uint32_t seed = 1; seed <= 10; seed++) {
        const Recovery on = recover(true, true, kinds, seed * 7919, what),
                       off = recover(false, false, kinds, seed * 7919, what);
        char text[120];
        snprintf(text, sizeof(text), "%d, %s, seed %u: %u ms, without old answers %u ms",
                 static_cast<int>(what), kinds, static_cast<unsigned>(seed), static_cast<unsigned>(on.over),
                 static_cast<unsigned>(off.client));
        TEST_ASSERT_TRUE_MESSAGE(on.over <= off.client + 4000, text);
        TEST_ASSERT_TRUE_MESSAGE(what == Back::kPlain || on.over <= 8000, text);
      }
    }
}

// Encrypted DNS is blocked, plain DNS works and is allowed: no outage, whatever else is asked.
struct OverPlain {
  unsigned fresh = 0, asked = 0, open = 0, seen = 0;
};
static void overPlain(OverPlain& r, bool enabled, const char* kinds, uint32_t dead, uint32_t phone,
                      uint32_t seed) {
  Rnd rnd{seed};
  House h(kinds, true, enabled, enabled);
  h.know(kHouse);
  std::vector<Lookup> v;
  const auto some = [&](const char* name, uint32_t every) {
    for (uint64_t t = rnd(every); t < 420000; t += every * 3 / 4 + rnd(every / 2)) v.push_back({t, name});
  };
  some("x1.example", dead);
  some("a.example", phone);
  std::sort(v.begin(), v.end(), [](const Lookup& a, const Lookup& b) { return a.at < b.at; });
  h.internet(false, true);
  const uint64_t begun = h.b->clock.monotonicMs();
  h.run(v, 430000, [&] {
    if (h.b->clock.monotonicMs() - begun > 120000) r.seen++, r.open += h.b->gate.open();
    return false;
  });
  for (size_t i = 0; i < v.size(); i++)
    if (v[i].at > 120000 && v[i].name[0] == 'a') r.asked++, r.fresh += h.fresh(i);
}

static void test_plain_dns_that_works_is_no_outage() {
  for (const char* kinds : {"ttu", "tttthhuu"})
    for (const uint32_t dead : {1000u, 2000u, 5000u}) {
      OverPlain on, off;
      for (uint32_t seed = 1; seed <= 4; seed++) {
        overPlain(on, true, kinds, dead, seed % 2 ? 5000 : 10000, seed * 7919);
        overPlain(off, false, kinds, dead, seed % 2 ? 5000 : 10000, seed * 7919);
      }
      char what[120];
      snprintf(what, sizeof(what), "%s, dead every %u: %u of %u fresh, without old answers %u; open %u of %u",
               kinds, static_cast<unsigned>(dead), on.fresh, on.asked, off.fresh, on.open, on.seen);
      TEST_ASSERT_TRUE_MESSAGE(on.fresh * 100 >= off.fresh * 97, what);
      TEST_ASSERT_TRUE_MESSAGE(on.open == 0, what);
    }
}

// And when that goes too, old answers come at once again: after two checks, as one may be a lost packet.
static void test_an_outage_while_plain_dns_is_in_use() {
  for (const char* kinds : {"ttu", "tttthhuu"}) {
    House h(kinds, true, true, true);
    h.know(kHouse);
    std::vector<Lookup> v;
    for (uint64_t t = 0; t < 120000; t += 1000) v.push_back({t, kHouse[t / 1000 % 4]});
    h.internet(false, true);
    h.run(v, 120000, [] { return false; });
    TEST_ASSERT_TRUE(h.b->fwd->plainFallbackActive());
    TEST_ASSERT_FALSE(h.b->gate.open());
    h.internet(false);
    TEST_ASSERT_TRUE(h.run(v, 120000, [&] { return h.b->gate.open(); }) <= 15000);
  }
}

// One name whose own server is dead, asked again and again, and a phone: what the review found.
static void test_one_dead_name_does_not_keep_an_outage_going() {
  for (const uint32_t deadEvery : {500u, 1000u, 2000u, 5000u})
    for (const uint32_t phoneEvery : {1000u, 3000u, 10000u}) {
      House h("ttu", false, true, true);
      h.know(kHouse);
      std::vector<Lookup> v;
      for (uint64_t t = 0; t < 120000; t += 100) {
        if (t % deadEvery == 0) v.push_back({t, "x1.example"});
        if (t % phoneEvery == 300) v.push_back({t, "a.example"});
      }
      h.internet(false);
      h.run(v, 60000, [] { return false; });
      TEST_ASSERT_TRUE(h.b->gate.open());
      h.internet(true);
      // The next check is due after 3 s, the handshake takes 0.4 s. And the phone has to ask.
      const uint64_t ms = h.run(v, 120000, [&] {
        for (size_t i = 0; i < h.asked.size(); i++)
          if (v[i].name[0] == 'a' && h.fresh(i)) return true;
        return false;
      });
      TEST_ASSERT_TRUE(ms <= 3000 + 1000 + 400 + phoneEvery + 100);
    }
}

// How long after the first lookup of an outage known names are answered at once. 0 = never.
static uint64_t onset(const char* kinds, bool allowPlain, House::Cut how, bool connected, uint32_t everyMs) {
  House h(kinds, allowPlain, true, true);
  h.how = how;
  h.know(kHouse);
  if (connected) h.b->get("new.example");
  std::vector<Lookup> v;
  for (uint64_t t = 0; t < 300000; t += everyMs) v.push_back({t, kHouse[t / everyMs % 4]});
  h.internet(false);
  const uint64_t ms = h.run(v, 300000, [&] { return h.b->gate.open(); });
  for (size_t i = 0; i < h.asked.size(); i++)  // nobody gets an error
    TEST_ASSERT_TRUE(!h.reply(i).done || h.reply(i).stale);
  return h.b->gate.open() ? ms : 0;
}

static void test_old_answers_come_at_once_soon_after_the_internet_is_gone() {
  for (const char* kinds : {"tu", "ttuu", "tttthhuu"})
    for (const bool allowPlain : {false, true})
      for (const auto how : {House::Cut::kNothingComesBack, House::Cut::kNoRoute})
        for (const bool connected : {false, true})
          for (const uint32_t every : {300u, 1000u, 5000u}) {
            const uint64_t ms = onset(kinds, allowPlain, how, connected, every);
            char what[100];
            snprintf(what, sizeof(what), "%s, no route %d, connected %d, every %u ms: %u ms", kinds,
                     how == House::Cut::kNoRoute, connected, static_cast<unsigned>(every),
                     static_cast<unsigned>(ms));
            TEST_ASSERT_TRUE_MESSAGE(ms > 0 && ms <= 4500, what);  // the first failure comes after 1 s
          }
}

// Captive portals and broken providers: they take the connection, and that is all.
static void test_providers_that_connect_and_never_answer() {
  House h("ttu", false, true, true);
  h.know(kHouse);
  for (auto& x : h.t) x->responder = [](const Bytes&) { return Bytes{}; };
  std::vector<Lookup> v;
  for (uint64_t t = 0; t < 120000; t += 500) v.push_back({t, kHouse[t / 500 % 4]});
  const uint64_t ms = h.run(v, 60000, [&] { return h.b->gate.open(); });
  TEST_ASSERT_TRUE(ms <= 8000);
  const size_t from = h.asked.size();
  h.run({v.begin(), v.begin() + 120}, 60000, [] { return false; });  // a handshake changes nothing
  TEST_ASSERT_TRUE(from && h.b->gate.open());
  for (size_t i = 0; i < h.asked.size(); i++)
    TEST_ASSERT_TRUE(h.reply(i).stale && h.reply(i).waitedMs < 1000);
}

static void test_no_room_for_a_lookup() {
  Board b;
  b.get("shop.example");
  b.pass(301 * 1000);
  b.internet(false, FakeTransport::Mode::kSilent);
  for (size_t i = 0; i < upstream::Forwarder::kMaxInFlight; i++) b.ask("n" + std::to_string(i) + ".example");
  TEST_ASSERT_FALSE(b.gate.open());  // nobody knows yet
  const size_t known = b.ask("shop.example"), unknown = b.ask("never.example");
  TEST_ASSERT_TRUE(b.replies[known].done && b.replies[known].stale);
  TEST_ASSERT_TRUE(b.replies[unknown].done);
  TEST_ASSERT_EQUAL(2, b.replies[unknown].rcode());
  b.gate.setEnabled(false);
  const size_t off = b.ask("shop.example");
  TEST_ASSERT_TRUE(b.replies[off].done);
  TEST_ASSERT_EQUAL(2, b.replies[off].rcode());
}

// What the DNS tasks ask of the gate: each step once, in this order.
static void test_the_steps_of_a_lookup() {
  upstream::OutageGate g;
  std::string did;
  const auto miss = [&](size_t old, bool room) {
    did.clear();
    return g.onMiss([&] { return did += "old ", old; },
                    [&](bool answered) { return did += answered ? "send! " : "send ", room; },
                    [&] { return did += "fail", size_t{1}; });
  };
  const auto is = [&](size_t want, size_t got, const char* steps) {
    TEST_ASSERT_EQUAL(want, got);
    TEST_ASSERT_EQUAL_STRING(steps, did.c_str());
  };
  is(0, miss(7, true), "send ");
  is(7, miss(7, false), "send old ");
  is(1, miss(0, false), "send old fail");
  g.update(true);
  is(7, miss(7, true), "old send! ");
  is(7, miss(7, false), "old send! ");
  is(0, miss(0, true), "old send ");
  is(1, miss(0, false), "old send fail");
  g.setEnabled(false);
  is(0, miss(7, true), "send ");
  is(1, miss(7, false), "send fail");
  const auto failed = [&](Failure why, size_t old) {
    did.clear();
    return g.onFailure(why, [&] { return did += "old ", old; }, [&] { return did += "fail", size_t{1}; });
  };
  is(1, failed(Failure::kNoAnswer, 7), "fail");
  g.setEnabled(true);
  is(7, failed(Failure::kNoAnswer, 7), "old ");
  is(1, failed(Failure::kNoAnswer, 0), "old fail");
  is(1, failed(Failure::kTooBig, 7), "fail");
}

// The one builder for stored answers: an old one is marked for both kinds of lookup.
static void test_the_reply_from_a_stored_answer() {
  const Bytes pkt = makeQuery("shop.example", dns::kTypeA, edns());
  dns::Query q, target;
  TEST_ASSERT_TRUE(dns::parseQuery(pkt.data(), pkt.size(), q) == dns::ParseStatus::kOk);
  Bytes wire;
  putName(wire, "target.example");
  dns::RewriteAnswer rw;
  rw.end = dns::RewriteAnswer::End::kForward;
  TEST_ASSERT_TRUE(rw.addHop(wire.data(), wire.size()));
  TEST_ASSERT_TRUE(dns::rewriteTargetQuery(q, rw, target));
  for (const bool rewritten : {false, true})
    for (const bool stale : {false, true}) {
      const dns::Query& asked = rewritten ? target : q;
      Bytes a = ResponseBuilder(1, asked.qname, dns::kTypeA, 0x81A0).answerA(30, 1, 2, 3, 4).build();
      dns::ClientReplyOptions co;
      co.sizeLimit = 1232;
      co.stale = stale;
      uint8_t out[512];
      const auto build = [&](const uint8_t* from, uint8_t* to, size_t cap) {
        return dns::buildStoredReply(asked, rewritten ? &q : nullptr, &rw, from, a.size(), co, to, cap);
      };
      const size_t n = build(a.data(), out, sizeof(out));
      TEST_ASSERT_TRUE(n > 0);
      const Bytes r(out, out + n);
      if (stale) TEST_ASSERT_EQUAL(dns::kEdeStale, get16(r, n - 2));
      if (!stale) TEST_ASSERT_EQUAL(0, get16(r, n - 2));  // an OPT without options
      a.resize(600);
      TEST_ASSERT_EQUAL(0, build(a.data(), a.data() + 10, 500));  // would read what it has written
      TEST_ASSERT_EQUAL(0, build(a.data() + 10, a.data(), 500));
    }
}

static void test_what_is_no_outage() {
  // Names whose own servers are dead, and nothing else is asked.
  for (const char* kinds : {"tu", "ttu", "thu", "tttthhuu"}) {
    House h(kinds, false, true, true);
    h.know(kHouse);
    std::vector<Lookup> v;
    for (uint64_t t = 0; t < 120000; t += 700) v.push_back({t, kHouse[4 + t / 700 % 4]});
    h.run(v, 120000, [&] {
      TEST_ASSERT_FALSE(h.b->gate.open());
      return false;
    });
  }
  // A gap of half a second in the Wi-Fi: every connect fails at once.
  House h("tttthhuu", true, true, true);
  h.know(kHouse);
  h.how = House::Cut::kNoRoute;
  h.internet(false);
  h.run({{0, "a.example"}, {250, "b.example"}}, 500, [] { return false; });
  TEST_ASSERT_FALSE(h.b->gate.open());
  h.internet(true);
  h.run({{0, "a.example"}}, 1000, [] { return false; });
  TEST_ASSERT_TRUE(h.fresh(0));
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
  RUN_TEST(test_an_outage_ends_as_soon_whatever_is_asked);
  RUN_TEST(test_every_lookup_still_looks_for_the_internet);
  RUN_TEST(test_plain_dns_that_works_is_no_outage);
  RUN_TEST(test_an_outage_ends_as_soon_with_plain_dns);
  RUN_TEST(test_an_outage_while_plain_dns_is_in_use);
  RUN_TEST(test_one_dead_name_does_not_keep_an_outage_going);
  RUN_TEST(test_old_answers_come_at_once_soon_after_the_internet_is_gone);
  RUN_TEST(test_what_is_no_outage);
  RUN_TEST(test_providers_that_connect_and_never_answer);
  RUN_TEST(test_no_room_for_a_lookup);
  RUN_TEST(test_the_steps_of_a_lookup);
  RUN_TEST(test_the_reply_from_a_stored_answer);
  return UNITY_END();
}
