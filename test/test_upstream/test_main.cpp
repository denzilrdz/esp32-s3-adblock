// Tests for lib/core/upstream: health state machine, DoT/DoH framing, and the
// forwarder's fallback chain, hedging, deadlines, pipelining and plain fallback.

#include <unity.h>

#include <algorithm>
#include <cstring>
#include <memory>
#include <string>
#include <vector>

#include "fakes/capturing_logger.h"
#include "fakes/dns_builder.h"
#include "fakes/fake_clock.h"
#include "fakes/fake_random.h"
#include "fakes/fake_transport.h"
#include "upstream/forwarder.h"
#include "upstream/framing.h"
#include "upstream/health.h"

using namespace testdns;
using upstream::Forwarder;
using upstream::HealthState;
using upstream::IoStatus;
using upstream::OutageDetector;
using upstream::TransportKind;

// --- sink -------------------------------------------------------------------------

struct Result {
  uint32_t token;
  bool ok;
  bool authenticated;
  Bytes answer;
};

class RecordingSink final : public upstream::IForwarderSink {
 public:
  void onAnswer(uint32_t token, const dns::Query&, const uint8_t* answer, size_t len,
                const dns::ResponseInfo&, bool authenticated) override {
    results.push_back({token, true, authenticated, Bytes(answer, answer + len)});
  }
  void onFailure(uint32_t token, const dns::Query&, upstream::Failure why) override {
    results.push_back({token, false, false, {}});
    lastFailure = why;
  }
  upstream::Failure lastFailure = upstream::Failure::kNoAnswer;
  std::vector<Result> results;
};

// --- fixture ----------------------------------------------------------------------

static FakeClock fakeClock;
static FakeRandom fakeRandom;
static CapturingLogger logger;
static RecordingSink sink;
static std::unique_ptr<FakeTransport> dot1, dot2, doh, plain;
static std::unique_ptr<Forwarder> fwd;

static void build(upstream::ForwarderConfig cfg = {}) {
  upstream::ITransport* chain[] = {dot1.get(), dot2.get(), doh.get(), plain.get()};
  fwd = std::make_unique<Forwarder>(cfg, chain, 4, fakeClock, fakeRandom, logger, sink);
}

void setUp() {
  fakeClock = FakeClock{};
  fakeRandom = FakeRandom{};
  logger.lines.clear();
  sink.results.clear();
  dot1 = std::make_unique<FakeTransport>("cf-dot", TransportKind::kDoT, true, true);
  dot2 = std::make_unique<FakeTransport>("q9-dot", TransportKind::kDoT, true, true);
  doh = std::make_unique<FakeTransport>("cf-doh", TransportKind::kDoH, true, false);
  plain = std::make_unique<FakeTransport>("q9-udp", TransportKind::kUdp, false, true);
  build();
}
void tearDown() {
  fwd.reset();
}

static dns::Query query(const std::string& name, uint16_t id = 0x1111) {
  QueryOpts o;
  o.id = id;
  Bytes pkt = makeQuery(name, dns::kTypeA, o);
  dns::Query q;
  dns::parseQuery(pkt.data(), pkt.size(), q);
  return q;
}

static void downAll(FakeTransport& t) {
  t.mode = FakeTransport::Mode::kRefuseConnect;
}

// --- health -----------------------------------------------------------------------

static void test_health_goes_down_after_three_failures_and_backs_off() {
  upstream::UpstreamHealth h;
  TEST_ASSERT_EQUAL(static_cast<int>(HealthState::kUnknown), static_cast<int>(h.state()));
  h.onFailure(1000, 0);
  TEST_ASSERT_EQUAL(static_cast<int>(HealthState::kDegraded), static_cast<int>(h.state()));
  h.onFailure(1000, 0);
  h.onFailure(1000, 400);  // jitter: 1000 ms +/- 200 -> 800 + 400 % 401
  TEST_ASSERT_EQUAL(static_cast<int>(HealthState::kDown), static_cast<int>(h.state()));
  TEST_ASSERT_EQUAL_UINT32(1000, h.backoffMs());
  TEST_ASSERT_FALSE(h.available(1000 + 1199));
  TEST_ASSERT_TRUE(h.available(1000 + 1200));
}

static void test_health_probe_failure_doubles_backoff_and_success_recovers() {
  upstream::UpstreamHealth h;
  for (int i = 0; i < 3; i++) h.onFailure(0, 0);
  for (uint32_t expect : {2000u, 4000u, 8000u}) {
    h.beginProbe();
    TEST_ASSERT_EQUAL(static_cast<int>(HealthState::kProbing), static_cast<int>(h.state()));
    h.onFailure(0, 0);
    TEST_ASSERT_EQUAL_UINT32(expect, h.backoffMs());
  }
  h.beginProbe();
  h.onSuccess(42);
  TEST_ASSERT_EQUAL(static_cast<int>(HealthState::kUp), static_cast<int>(h.state()));
  TEST_ASSERT_EQUAL_UINT32(0, h.consecutiveFailures());
  TEST_ASSERT_EQUAL_UINT32(42, h.stats().lastLatencyMs);
}

static void test_health_backoff_is_capped() {
  upstream::HealthConfig cfg;
  cfg.jitterPercent = 0;
  upstream::UpstreamHealth h(cfg);
  for (int i = 0; i < 3; i++) h.onFailure(0, 0);
  for (int i = 0; i < 20; i++) {
    h.beginProbe();
    h.onFailure(0, 0);
  }
  TEST_ASSERT_EQUAL_UINT32(300000, h.backoffMs());
  TEST_ASSERT_TRUE(h.nextProbeMs() == 300000);
}

static void test_health_failures_while_down_dont_extend_the_backoff() {
  // Queries already in flight when an upstream goes Down time out afterwards. They are
  // leftovers of the same failure, not new evidence: only a failed probe doubles it.
  upstream::HealthConfig cfg;
  cfg.jitterPercent = 0;
  upstream::UpstreamHealth h(cfg);
  for (int i = 0; i < 3; i++) h.onFailure(0, 0);
  TEST_ASSERT_EQUAL_UINT32(1000, h.backoffMs());
  for (int i = 0; i < 20; i++) h.onFailure(10, 0);
  TEST_ASSERT_EQUAL(static_cast<int>(HealthState::kDown), static_cast<int>(h.state()));
  TEST_ASSERT_EQUAL_UINT32(1000, h.backoffMs());
  TEST_ASSERT_TRUE(h.nextProbeMs() == 1000);
  TEST_ASSERT_EQUAL_UINT32(23, h.stats().failed);  // still counted
}

// --- framing ----------------------------------------------------------------------

static void test_stream_deframer_handles_split_and_coalesced_frames() {
  uint8_t buf[64], out[64], framed[64];
  upstream::StreamDeframer d(buf, sizeof(buf));
  const uint8_t m1[] = {1, 2, 3}, m2[] = {9, 8};
  size_t n1 = upstream::frameForStream(m1, 3, framed, sizeof(framed));
  size_t n2 = upstream::frameForStream(m2, 2, framed + n1, sizeof(framed) - n1);
  TEST_ASSERT_TRUE(d.feed(framed, 1));  // half a length prefix
  TEST_ASSERT_EQUAL(0, d.next(out, sizeof(out)));
  TEST_ASSERT_TRUE(d.feed(framed + 1, n1 + n2 - 1));  // rest + whole second frame
  TEST_ASSERT_EQUAL(3, d.next(out, sizeof(out)));
  TEST_ASSERT_EQUAL_HEX8_ARRAY(m1, out, 3);
  TEST_ASSERT_EQUAL(2, d.next(out, sizeof(out)));
  TEST_ASSERT_EQUAL_HEX8_ARRAY(m2, out, 2);
  TEST_ASSERT_EQUAL(0, d.next(out, sizeof(out)));
}

static void test_stream_deframer_skips_oversized_frames() {
  // A DoT server may ignore our EDNS size: an answer too big for the buffer is dropped
  // (that one query fails over), and the frames around it still arrive.
  uint8_t buf[16], out[16], framed[64];
  upstream::StreamDeframer d(buf, sizeof(buf));
  const uint8_t m1[] = {1, 2, 3}, m2[] = {7, 7};
  size_t n = upstream::frameForStream(m1, 3, framed, sizeof(framed));
  framed[n++] = 0;  // frame claiming 30 bytes: can never fit 16
  framed[n++] = 30;
  for (int i = 0; i < 30; i++) framed[n++] = 0xEE;
  n += upstream::frameForStream(m2, 2, framed + n, sizeof(framed) - n);
  for (size_t i = 0; i < n; i += 5) {  // arbitrary TLS record boundaries
    TEST_ASSERT_TRUE(d.feed(framed + i, n - i < 5 ? n - i : 5));
    while (size_t got = d.next(out, sizeof(out))) {
      TEST_ASSERT_TRUE((got == 3 && out[0] == 1) || (got == 2 && out[0] == 7));
    }
  }
  TEST_ASSERT_FALSE(d.failed());
  TEST_ASSERT_EQUAL_UINT32(1, d.skipped());
  TEST_ASSERT_EQUAL(0, d.buffered());

  // A huge length prefix arriving alone, then its body in pieces.
  upstream::StreamDeframer e(buf, sizeof(buf));
  const uint8_t huge[] = {0x10, 0x00};  // claims 4096 bytes
  TEST_ASSERT_TRUE(e.feed(huge, 2));
  uint8_t junk[512] = {0};
  for (int i = 0; i < 8; i++) TEST_ASSERT_TRUE(e.feed(junk, sizeof(junk)));
  TEST_ASSERT_EQUAL(0, e.next(out, sizeof(out)));
  n = upstream::frameForStream(m2, 2, framed, sizeof(framed));
  TEST_ASSERT_TRUE(e.feed(framed, n));
  TEST_ASSERT_EQUAL(2, e.next(out, sizeof(out)));
  TEST_ASSERT_EQUAL_UINT32(1, e.skipped());

  uint8_t small[2];
  TEST_ASSERT_EQUAL(0, upstream::frameForStream(out, 1, small, sizeof(small)));
}

static void test_stream_deframer_reports_dropped_frame_ids() {
  // Audit 2026-11: a skipped oversized answer left its query waiting for the deadline,
  // which then blamed a healthy upstream. Its ID lets the forwarder fail just that one.
  uint8_t buf[16], out[16], framed[64];
  upstream::StreamDeframer d(buf, sizeof(buf));
  size_t n = 0;
  framed[n++] = 0;
  framed[n++] = 30;  // can never fit 16
  framed[n++] = 0xAB;
  framed[n++] = 0xCD;  // its DNS ID
  for (int i = 0; i < 28; i++) framed[n++] = 0xEE;
  for (size_t i = 0; i < n; i++) TEST_ASSERT_TRUE(d.feed(framed + i, 1));  // byte by byte
  TEST_ASSERT_EQUAL(0, d.next(out, sizeof(out)));
  uint16_t id = 0;
  TEST_ASSERT_TRUE(d.takeDropped(id));
  TEST_ASSERT_EQUAL_HEX16(0xABCD, id);
  TEST_ASSERT_FALSE(d.takeDropped(id));
}

static void test_http_parser_skips_a_body_too_big_for_the_buffer() {
  uint8_t buf[256];
  upstream::HttpResponseParser p(buf, sizeof(buf));
  std::string head =
      "HTTP/1.1 200 OK\r\nContent-Type: application/dns-message\r\nContent-Length: 1000\r\n\r\n";
  std::string body(1000, 'x');
  body[0] = '\x12';
  body[1] = '\x34';
  const std::string all = head + body;
  upstream::HttpResponseParser::State st = upstream::HttpResponseParser::State::kHead;
  for (size_t i = 0; i < all.size(); i += 100)
    st = p.feed(reinterpret_cast<const uint8_t*>(all.data()) + i, std::min<size_t>(100, all.size() - i));
  TEST_ASSERT_EQUAL(static_cast<int>(upstream::HttpResponseParser::State::kComplete), static_cast<int>(st));
  TEST_ASSERT_TRUE(p.tooBig());
  uint16_t id = 0;
  TEST_ASSERT_TRUE(p.tooBigId(id));
  TEST_ASSERT_EQUAL_HEX16(0x1234, id);
  TEST_ASSERT_EQUAL(200, p.status());
  // Bytes after it are still refused (no HTTP pipelining).
  TEST_ASSERT_EQUAL(static_cast<int>(upstream::HttpResponseParser::State::kError),
                    static_cast<int>(p.feed(reinterpret_cast<const uint8_t*>("H"), 1)));
  p.reset();
  TEST_ASSERT_FALSE(p.tooBig());
}

static void test_http_parser_body_cap_below_the_buffer() {
  // Review 2026-11: the parser's buffer (head + 4 KB) is bigger than the forwarder's
  // answer buffer, so a 4.1-4.5 KB DoH answer completed normally and the transport
  // then failed (closed + blamed) on it. maxBody makes those "too big" as well.
  uint8_t buf[600];
  upstream::HttpResponseParser p(buf, sizeof(buf), 300);
  std::string all = "HTTP/1.1 200 OK\r\nContent-Type: application/dns-message\r\nContent-Length: 400\r\n\r\n";
  std::string body(400, 'x');
  body[0] = '\xAB';
  body[1] = '\xCD';
  all += body;
  TEST_ASSERT_TRUE(all.size() <= sizeof(buf));  // it would fit the buffer
  const auto st = p.feed(reinterpret_cast<const uint8_t*>(all.data()), all.size());
  TEST_ASSERT_EQUAL(static_cast<int>(upstream::HttpResponseParser::State::kComplete), static_cast<int>(st));
  TEST_ASSERT_TRUE(p.tooBig());
  uint16_t id = 0;
  TEST_ASSERT_TRUE(p.tooBigId(id));
  TEST_ASSERT_EQUAL_HEX16(0xABCD, id);
}

static void test_stream_deframer_fails_only_when_full_of_untaken_frames() {
  uint8_t buf[8], framed[16];
  upstream::StreamDeframer d(buf, sizeof(buf));
  const uint8_t m[] = {1, 2};
  size_t n = upstream::frameForStream(m, 2, framed, sizeof(framed));
  n += upstream::frameForStream(m, 2, framed + n, sizeof(framed) - n);  // 8 bytes: fills it
  TEST_ASSERT_TRUE(d.feed(framed, n));
  TEST_ASSERT_FALSE(d.feed(framed, 1));  // nobody called next()
  TEST_ASSERT_TRUE(d.failed());
}

static void test_doh_request_head() {
  uint8_t out[512];
  size_t n = upstream::buildDohRequestHead("cloudflare-dns.com", "/dns-query", 128, out, sizeof(out));
  std::string s(reinterpret_cast<char*>(out), n);
  TEST_ASSERT_TRUE(s.rfind("POST /dns-query HTTP/1.1\r\n", 0) == 0);
  TEST_ASSERT_TRUE(s.find("Host: cloudflare-dns.com\r\n") != std::string::npos);
  TEST_ASSERT_TRUE(s.find("Content-Type: application/dns-message\r\n") != std::string::npos);
  TEST_ASSERT_TRUE(s.find("Content-Length: 128\r\n") != std::string::npos);
  TEST_ASSERT_TRUE(s.size() >= 4 && s.compare(s.size() - 4, 4, "\r\n\r\n") == 0);
  TEST_ASSERT_EQUAL(0, upstream::buildDohRequestHead("h", "/p", 1, out, 20));
}

static upstream::HttpResponseParser::State feedAll(upstream::HttpResponseParser& p, const std::string& s,
                                                   size_t step) {
  upstream::HttpResponseParser::State st = p.state();
  for (size_t i = 0; i < s.size(); i += step) {
    size_t n = std::min(step, s.size() - i);
    st = p.feed(reinterpret_cast<const uint8_t*>(s.data() + i), n);
  }
  return st;
}

static void test_http_parser_complete_response_byte_by_byte() {
  uint8_t buf[512];
  upstream::HttpResponseParser p(buf, sizeof(buf));
  std::string r =
      "HTTP/1.1 200 OK\r\nContent-Type: application/dns-message\r\n"
      "content-length: 5\r\nConnection: keep-alive\r\n\r\nABCDE";
  TEST_ASSERT_EQUAL(static_cast<int>(upstream::HttpResponseParser::State::kComplete),
                    static_cast<int>(feedAll(p, r, 1)));
  TEST_ASSERT_EQUAL(200, p.status());
  TEST_ASSERT_TRUE(p.keepAlive());
  TEST_ASSERT_TRUE(p.dnsMessageType());
  TEST_ASSERT_EQUAL(5, p.bodyLen());
  TEST_ASSERT_EQUAL_MEMORY("ABCDE", p.body(), 5);
  p.reset();
  r = "HTTP/1.1 505 HTTP Version Not Supported\r\nContent-Length: 0\r\nConnection: close\r\n\r\n";
  TEST_ASSERT_EQUAL(static_cast<int>(upstream::HttpResponseParser::State::kComplete),
                    static_cast<int>(feedAll(p, r, 7)));
  TEST_ASSERT_EQUAL(505, p.status());
  TEST_ASSERT_FALSE(p.keepAlive());
}

static void test_http_parser_rejects_bad_input() {
  uint8_t buf[256];
  upstream::HttpResponseParser p(buf, sizeof(buf));
  const char* bad[] = {
      "HTTP/1.1 200 OK\r\nTransfer-Encoding: chunked\r\n\r\n",  // chunked unsupported
      "HTTP/1.1 200 OK\r\nContent-Type: x\r\n\r\n",             // no length
      "HTTP/1.1 2x0 OK\r\nContent-Length: 1\r\n\r\nA",          // bad status
      "HTTP/1.1 200 OK\r\nContent-Length: 99999999\r\n\r\n",    // absurd length
      "HTTP/1.1 200 OK\r\nContent-Length: 1\r\nContent-Length: 1\r\n\r\nA",
      "HTTP/1.1 200 OK\r\nContent-Length: 1\r\n\r\nAB",  // trailing junk
      "SMTP ready\r\n\r\n",
  };
  for (const char* b : bad) {
    p.reset();
    TEST_ASSERT_EQUAL_MESSAGE(static_cast<int>(upstream::HttpResponseParser::State::kError),
                              static_cast<int>(feedAll(p, b, 3)), b);
  }
  p.reset();
  // A body bigger than the buffer is skipped, not an error (the connection stays usable).
  std::string big = "HTTP/1.1 200 OK\r\nContent-Length: 300\r\n\r\n";
  TEST_ASSERT_EQUAL(static_cast<int>(upstream::HttpResponseParser::State::kBody),
                    static_cast<int>(feedAll(p, big, 50)));
  TEST_ASSERT_TRUE(p.tooBig());
}

// --- forwarder ----------------------------------------------------------------------

static void test_answers_from_primary_dot_with_opt_stripped() {
  TEST_ASSERT_TRUE(fwd->submit(7, query("Example.com")));
  fwd->poll(0);
  TEST_ASSERT_EQUAL(1, sink.results.size());
  const Result& r = sink.results[0];
  TEST_ASSERT_TRUE(r.ok);
  TEST_ASSERT_EQUAL_UINT32(7, r.token);
  TEST_ASSERT_TRUE(r.authenticated);
  TEST_ASSERT_EQUAL(0, get16(r.answer, 10));  // OPT removed before the sink
  TEST_ASSERT_EQUAL(1, dot1->sent.size());
  TEST_ASSERT_EQUAL(0, dot1->sent[0].size() % 128);        // padded query
  TEST_ASSERT_NOT_EQUAL(0x1111, get16(dot1->sent[0], 0));  // fresh upstream ID
  TEST_ASSERT_EQUAL(0, dot2->sent.size());
  TEST_ASSERT_EQUAL(static_cast<int>(HealthState::kUp), static_cast<int>(fwd->upstreamStatus(0).state));
  TEST_ASSERT_EQUAL(0, fwd->inFlight());
}

static void test_falls_through_to_next_upstream_when_connect_fails() {
  downAll(*dot1);
  fwd->submit(1, query("a.example"));
  fwd->poll(0);
  TEST_ASSERT_EQUAL(1, sink.results.size());
  TEST_ASSERT_TRUE(sink.results[0].ok);
  TEST_ASSERT_EQUAL(1, dot2->sent.size());
  TEST_ASSERT_EQUAL(static_cast<int>(HealthState::kDegraded), static_cast<int>(fwd->upstreamStatus(0).state));
}

static void test_down_upstream_is_skipped_until_backoff_then_probed() {
  downAll(*dot1);
  for (int i = 0; i < 3; i++) {
    fwd->submit(i, query("q" + std::to_string(i) + ".example"));
    fwd->poll(0);
  }
  TEST_ASSERT_EQUAL(static_cast<int>(HealthState::kDown), static_cast<int>(fwd->upstreamStatus(0).state));
  const int connectsWhenDown = dot1->connects;
  fwd->submit(10, query("skip.example"));
  fwd->poll(0);
  TEST_ASSERT_EQUAL(connectsWhenDown, dot1->connects);  // not even attempted
  dot1->mode = FakeTransport::Mode::kAnswer;            // primary recovers
  fakeClock.advanceMs(1300);                            // > 1 s backoff + jitter
  fwd->submit(11, query("probe.example"));
  fwd->poll(0);
  TEST_ASSERT_EQUAL(connectsWhenDown + 1, dot1->connects);
  TEST_ASSERT_EQUAL(static_cast<int>(HealthState::kUp), static_cast<int>(fwd->upstreamStatus(0).state));
  TEST_ASSERT_EQUAL(1, logger.count(hal::LogLevel::kInfo, "cf-dot: probing -> up"));
}

static void test_slow_upstream_is_hedged_and_late_reply_ignored() {
  dot1->holdReplies = true;  // primary answers, but late
  fwd->submit(5, query("slow.example"));
  fwd->poll(0);
  TEST_ASSERT_EQUAL(0, sink.results.size());
  fakeClock.advanceMs(1199);
  fwd->poll(0);
  TEST_ASSERT_EQUAL(0, dot2->sent.size());
  fakeClock.advanceMs(1);
  fwd->poll(0);  // hedge: re-sent to dot2, which answers immediately
  TEST_ASSERT_EQUAL(1, dot2->sent.size());
  fwd->poll(0);
  TEST_ASSERT_EQUAL(1, sink.results.size());
  TEST_ASSERT_TRUE(sink.results[0].ok);
  dot1->release();
  fwd->poll(0);  // the late primary answer must not produce a second result
  TEST_ASSERT_EQUAL(1, sink.results.size());
}

static void test_deadline_gives_servfail() {
  dot1->mode = dot2->mode = doh->mode = FakeTransport::Mode::kSilent;
  fwd->submit(9, query("blackhole.example"));
  for (int i = 0; i < 30; i++) {
    fakeClock.advanceMs(100);
    fwd->poll(0);
  }
  TEST_ASSERT_EQUAL(1, sink.results.size());
  TEST_ASSERT_FALSE(sink.results[0].ok);
  TEST_ASSERT_EQUAL(0, fwd->inFlight());
  TEST_ASSERT_EQUAL(0, plain->sent.size());  // silence is not "Down": no plain fallback
}

static void test_plain_fallback_only_when_all_encrypted_down_and_logged_once() {
  downAll(*dot1);
  downAll(*dot2);
  downAll(*doh);
  // A failing-but-not-yet-Down encrypted chain must not leak the query in plain text.
  fwd->submit(0, query("p0.example"));
  fwd->poll(0);
  TEST_ASSERT_EQUAL(0, plain->sent.size());
  TEST_ASSERT_FALSE(sink.results.back().ok);
  TEST_ASSERT_FALSE(fwd->plainFallbackActive());
  for (int i = 1; i < 5; i++) {
    fwd->submit(i, query("p" + std::to_string(i) + ".example"));
    fwd->poll(0);
  }
  // Once all three are Down, queries go to plain UDP and are marked unauthenticated.
  TEST_ASSERT_TRUE(fwd->plainFallbackActive());
  TEST_ASSERT_TRUE(plain->sent.size() >= 1);
  TEST_ASSERT_FALSE(sink.results.back().authenticated);
  TEST_ASSERT_TRUE(sink.results.back().ok);
  TEST_ASSERT_EQUAL(1, logger.count(hal::LogLevel::kWarn, "using PLAIN DNS"));

  dot1->mode = FakeTransport::Mode::kAnswer;  // Cloudflare comes back
  fakeClock.advanceMs(1300);
  fwd->submit(99, query("back.example"));
  fwd->poll(0);
  TEST_ASSERT_TRUE(sink.results.back().authenticated);
  TEST_ASSERT_FALSE(fwd->plainFallbackActive());
  TEST_ASSERT_EQUAL(1, logger.count(hal::LogLevel::kInfo, "plain DNS fallback off"));
}

static void test_strict_mode_servfails_instead_of_plain() {
  upstream::ForwarderConfig cfg;
  cfg.allowPlainFallback = false;
  build(cfg);
  downAll(*dot1);
  downAll(*dot2);
  downAll(*doh);
  for (int i = 0; i < 5; i++) {
    fwd->submit(i, query("s" + std::to_string(i) + ".example"));
    fwd->poll(0);
  }
  TEST_ASSERT_EQUAL(0, plain->sent.size());
  TEST_ASSERT_FALSE(sink.results.back().ok);
  TEST_ASSERT_FALSE(fwd->plainFallbackActive());
}

static void test_forged_or_mismatched_replies_are_ignored() {
  dot1->responder = [](const Bytes& q) {
    dns::Query parsed;
    dns::parseQuery(q.data(), q.size(), parsed);
    // Wrong ID, then right ID but different name: neither may be accepted.
    return ResponseBuilder(static_cast<uint16_t>(get16(q, 0) + 1), parsed.qname, 1)
        .answerA(60, 6, 6, 6, 6)
        .build();
  };
  fwd->submit(1, query("bank.example"));
  dot1->inbox.push_back(ResponseBuilder(0, "evil.example", 1).answerA(60, 6, 6, 6, 6).build());
  fwd->poll(0);
  TEST_ASSERT_EQUAL(0, sink.results.size());
  TEST_ASSERT_EQUAL(1, fwd->inFlight());
}

static void test_pipelines_queries_and_matches_out_of_order_replies() {
  dot1->holdReplies = true;
  fwd->submit(1, query("one.example", 1));
  fwd->submit(2, query("two.example", 2));
  fwd->submit(3, query("three.example", 3));
  TEST_ASSERT_EQUAL(3, dot1->sent.size());  // all sent before any reply
  dot1->release(/*reversed=*/true);
  fwd->poll(0);
  TEST_ASSERT_EQUAL(3, sink.results.size());
  TEST_ASSERT_EQUAL_UINT32(3, sink.results[0].token);
  TEST_ASSERT_EQUAL_UINT32(2, sink.results[1].token);
  TEST_ASSERT_EQUAL_UINT32(1, sink.results[2].token);
  // Each answer is for the right name.
  dns::Query q3 = query("three.example");
  TEST_ASSERT_TRUE(dns::responseMatches(sink.results[0].answer.data(), sink.results[0].answer.size(),
                                        get16(sink.results[0].answer, 0), q3));
}

static void test_doh_sends_one_request_at_a_time() {
  downAll(*dot1);
  downAll(*dot2);
  for (int i = 0; i < 3; i++) {  // take both DoT upstreams Down
    fwd->submit(100 + i, query("warm" + std::to_string(i) + ".example"));
    fwd->poll(0);
  }
  sink.results.clear();
  doh->sent.clear();
  doh->holdReplies = true;
  fwd->submit(1, query("x.example"));
  fwd->submit(2, query("y.example"));
  TEST_ASSERT_EQUAL(1, doh->sent.size());
  doh->release();
  fwd->poll(0);  // first answered, second sent
  TEST_ASSERT_EQUAL(2, doh->sent.size());
  doh->release();
  fwd->poll(0);
  TEST_ASSERT_EQUAL(2, sink.results.size());
}

static void test_table_full_rejects_submit() {
  dot1->mode = FakeTransport::Mode::kSilent;
  for (size_t i = 0; i < Forwarder::kMaxInFlight; i++)
    TEST_ASSERT_TRUE(fwd->submit(static_cast<uint32_t>(i), query("f" + std::to_string(i) + ".example")));
  TEST_ASSERT_FALSE(fwd->submit(999, query("overflow.example")));
}

static void test_closed_connection_reroutes_in_flight_queries() {
  dot1->mode = FakeTransport::Mode::kCloseAfterSend;
  fwd->submit(1, query("c.example"));
  fwd->poll(0);  // dot1 reports closed -> rerouted to dot2 -> answered
  fwd->poll(0);
  TEST_ASSERT_EQUAL(1, sink.results.size());
  TEST_ASSERT_TRUE(sink.results[0].ok);
  TEST_ASSERT_EQUAL(1, dot2->sent.size());
}

static void test_malformed_reply_counts_as_failure_and_reroutes() {
  dot1->responder = [](const Bytes& q) {
    dns::Query parsed;
    dns::parseQuery(q.data(), q.size(), parsed);
    Bytes r = ResponseBuilder(get16(q, 0), parsed.qname, 1).opt().answerA(60, 1, 1, 1, 1).build();
    r[7] = 1;  // ANCOUNT 1, ARCOUNT 1: but the OPT comes first (not last)
    r[11] = 1;
    return r;
  };
  fwd->submit(1, query("m.example"));
  fwd->poll(0);
  fwd->poll(0);
  TEST_ASSERT_EQUAL(1, sink.results.size());
  TEST_ASSERT_TRUE(sink.results[0].ok);
  TEST_ASSERT_EQUAL(1, dot2->sent.size());
  TEST_ASSERT_EQUAL(1, logger.count(hal::LogLevel::kWarn, "malformed reply"));
}

static void test_failed_send_reroutes_other_pipelined_queries() {
  dot1->holdReplies = true;
  fwd->submit(1, query("first.example"));
  dot1->mode = FakeTransport::Mode::kFailSend;
  fwd->submit(2, query("second.example"));
  fwd->poll(0);
  TEST_ASSERT_EQUAL(2, sink.results.size());
  TEST_ASSERT_TRUE(sink.results[0].ok);
  TEST_ASSERT_TRUE(sink.results[1].ok);
  TEST_ASSERT_EQUAL_UINT32(1, fwd->upstreamStatus(0).stats.failed);
  TEST_ASSERT_EQUAL(2, dot2->sent.size());
}

static void test_abandoned_doh_request_closes_stream() {
  upstream::ForwarderConfig cfg;
  cfg.allowPlainFallback = false;
  upstream::ITransport* chain[] = {doh.get()};
  fwd = std::make_unique<Forwarder>(cfg, chain, 1, fakeClock, fakeRandom, logger, sink);
  doh->mode = FakeTransport::Mode::kSilent;
  fwd->submit(1, query("timeout.example"));
  fakeClock.advanceMs(cfg.totalDeadlineMs + 1);
  fwd->poll(0);
  TEST_ASSERT_EQUAL(1, sink.results.size());
  TEST_ASSERT_FALSE(sink.results[0].ok);
  TEST_ASSERT_FALSE(doh->connected());
  doh->mode = FakeTransport::Mode::kAnswer;
  fwd->submit(2, query("next.example"));
  fwd->poll(0);
  TEST_ASSERT_EQUAL(2, sink.results.size());
  TEST_ASSERT_TRUE(sink.results[1].ok);
  TEST_ASSERT_EQUAL(2, doh->connects);
}

// At 160 MHz a full handshake takes up to 2.3 s, and a slow line adds to it.
static void test_a_slow_cpu_gets_more_time() {
  for (const bool slow : {false, true}) {
    setUp();
    upstream::ForwarderConfig cfg;
    if (slow) upstream::giveTimeForSlowCpu(cfg);
    TEST_ASSERT_LESS_THAN(cfg.maxBlockingMs, cfg.connectTimeoutMs);  // or no connect ever starts
    TEST_ASSERT_LESS_THAN(cfg.maxAgeMs, cfg.totalDeadlineMs);
    build(cfg);
    dot1->onConnect = [] { fakeClock.advanceMs(2900); };
    fwd->submit(1, query("first.example"));
    fwd->poll(0);
    TEST_ASSERT_EQUAL(1, sink.results.size());
    TEST_ASSERT_EQUAL(slow, sink.results[0].ok);
    TEST_ASSERT_EQUAL(1, dot1->connects);
  }
}

static void test_consecutive_slow_doh_queries_do_not_enable_plain_fallback() {
  const upstream::ForwarderConfig cfg;
  upstream::ITransport* chain[] = {doh.get(), plain.get()};
  fwd = std::make_unique<Forwarder>(cfg, chain, 2, fakeClock, fakeRandom, logger, sink);
  doh->holdReplies = true;
  // Every reply takes 2.6 s, after the 2.5 s client deadline. Closing the HTTP
  // stream discards that reply; a new TLS connection still succeeds each time.
  for (int i = 0; i < 6; ++i) {
    TEST_ASSERT_TRUE(fwd->submit(i, query("slow" + std::to_string(i) + ".example")));
    fakeClock.advanceMs(cfg.totalDeadlineMs);
    fwd->poll(0);
    fakeClock.advanceMs(100);
    TEST_ASSERT_FALSE(doh->held.empty());
    doh->held.pop_front();  // abandoned client response, now 2.6 s old
    if (!doh->held.empty()) {
      // The independent check has a longer deadline and receives its 2.6 s reply.
      fakeClock.advanceMs(2500);
      doh->release();
      fwd->poll(0);
    }
    TEST_ASSERT_EQUAL(0, fwd->inFlight());
    TEST_ASSERT_FALSE(fwd->plainFallbackActive());
    TEST_ASSERT_EQUAL(static_cast<int>(HealthState::kDegraded),
                      static_cast<int>(fwd->upstreamStatus(0).state));
  }
  TEST_ASSERT_EQUAL(8, doh->sent.size());  // six client queries and two independent checks
  TEST_ASSERT_EQUAL(6, doh->closes);
  TEST_ASSERT_EQUAL(0, plain->sent.size());
  TEST_ASSERT_EQUAL(6, sink.results.size());
  for (const Result& r : sink.results) TEST_ASSERT_FALSE(r.ok);
  TEST_ASSERT_EQUAL_UINT32(1, fwd->upstreamStatus(0).stats.failed);
  doh->holdReplies = false;
  fwd->submit(7, query("recovered.example"));
  fwd->poll(0);
  TEST_ASSERT_TRUE(sink.results.back().ok && sink.results.back().authenticated);
  TEST_ASSERT_EQUAL(static_cast<int>(HealthState::kUp), static_cast<int>(fwd->upstreamStatus(0).state));
}

static void test_silent_doh_is_confirmed_down_and_plain_fallback_recovers() {
  upstream::ForwarderConfig cfg;
  cfg.health.jitterPercent = 0;
  upstream::ITransport* chain[] = {doh.get(), plain.get()};
  fwd = std::make_unique<Forwarder>(cfg, chain, 2, fakeClock, fakeRandom, logger, sink);
  fwd->submit(0, query("working.example"));
  fwd->poll(0);
  TEST_ASSERT_TRUE(sink.results.back().ok);
  doh->mode = FakeTransport::Mode::kSilent;
  for (uint32_t i = 0; i < cfg.health.failuresToDown; ++i) {
    fwd->submit(i + 1, query("silent.example"));
    fakeClock.advanceMs(cfg.totalDeadlineMs);
    fwd->poll(0);
    TEST_ASSERT_FALSE(fwd->plainFallbackActive());
  }
  // Two more client deadlines pass while the longer independent probe runs.
  for (uint32_t i = 0; i < 2; ++i) {
    fwd->submit(4 + i, query("queued.example"));
    fakeClock.advanceMs(cfg.totalDeadlineMs);
    fwd->poll(0);
  }
  TEST_ASSERT_EQUAL(6, sink.results.size());  // no diagnostic result delivered to a client
  TEST_ASSERT_EQUAL(static_cast<int>(upstream::ProbeResult::kNone),
                    static_cast<int>(fwd->upstreamStatus(0).probe.result));
  TEST_ASSERT_EQUAL(static_cast<int>(HealthState::kDown), static_cast<int>(fwd->upstreamStatus(0).state));
  fwd->submit(10, query("fallback.example"));
  fwd->poll(0);
  TEST_ASSERT_TRUE(sink.results.back().ok);
  TEST_ASSERT_FALSE(sink.results.back().authenticated);
  TEST_ASSERT_TRUE(fwd->plainFallbackActive());
}

static void test_silent_doh_recovery_probe_backs_off() {
  upstream::ForwarderConfig cfg;
  cfg.health.jitterPercent = 0;
  upstream::ITransport* chain[] = {doh.get(), plain.get()};
  fwd = std::make_unique<Forwarder>(cfg, chain, 2, fakeClock, fakeRandom, logger, sink);
  doh->mode = FakeTransport::Mode::kRefuseConnect;
  for (uint32_t i = 0; i < cfg.health.failuresToDown; ++i) {
    fwd->submit(i, query("failed.example"));
    fwd->poll(0);
  }
  TEST_ASSERT_EQUAL(static_cast<int>(HealthState::kDown), static_cast<int>(fwd->upstreamStatus(0).state));
  fakeClock.advanceMs(cfg.health.baseBackoffMs);
  doh->mode = FakeTransport::Mode::kSilent;
  fwd->submit(10, query("retry.example"));
  TEST_ASSERT_EQUAL(static_cast<int>(HealthState::kProbing), static_cast<int>(fwd->upstreamStatus(0).state));
  fakeClock.advanceMs(cfg.totalDeadlineMs);
  fwd->poll(0);
  TEST_ASSERT_EQUAL(static_cast<int>(HealthState::kDown), static_cast<int>(fwd->upstreamStatus(0).state));
  TEST_ASSERT_EQUAL_UINT32(cfg.health.baseBackoffMs * 2, fwd->upstreamStatus(0).backoffMs);
  fwd->submit(11, query("fallback.example"));
  fwd->poll(0);
  TEST_ASSERT_TRUE(sink.results.back().ok);
  TEST_ASSERT_FALSE(sink.results.back().authenticated);
}

static void test_silent_doh_check_respects_strict_mode() {
  upstream::ForwarderConfig cfg;
  cfg.allowPlainFallback = false;
  upstream::ITransport* chain[] = {doh.get(), plain.get()};
  fwd = std::make_unique<Forwarder>(cfg, chain, 2, fakeClock, fakeRandom, logger, sink);
  doh->mode = FakeTransport::Mode::kSilent;
  for (uint32_t i = 0; i < cfg.health.failuresToDown; ++i) {
    fwd->submit(i, query("silent.example"));
    fakeClock.advanceMs(cfg.totalDeadlineMs);
    fwd->poll(0);
  }
  fakeClock.advanceMs(cfg.probeTimeoutMs);
  fwd->poll(0);
  TEST_ASSERT_EQUAL(static_cast<int>(HealthState::kDown), static_cast<int>(fwd->upstreamStatus(0).state));
  fwd->submit(10, query("strict.example"));
  fwd->poll(0);
  TEST_ASSERT_FALSE(sink.results.back().ok);
  TEST_ASSERT_EQUAL(0, plain->sent.size());
}

static void test_doh_health_check_does_not_delay_other_encrypted_resolver() {
  upstream::ForwarderConfig cfg;
  upstream::ITransport* chain[] = {doh.get(), dot1.get(), plain.get()};
  fwd = std::make_unique<Forwarder>(cfg, chain, 3, fakeClock, fakeRandom, logger, sink);
  doh->mode = FakeTransport::Mode::kSilent;
  for (uint32_t i = 0; i < cfg.health.failuresToDown; ++i) {
    fwd->submit(i, query("hedged.example"));
    fakeClock.advanceMs(cfg.hedgeAfterMs);
    fwd->poll(0);
    fwd->poll(0);
  }
  TEST_ASSERT_EQUAL(cfg.health.failuresToDown + 1, doh->sent.size());
  fwd->submit(10, query("next.example"));
  fwd->poll(0);
  TEST_ASSERT_EQUAL(cfg.health.failuresToDown + 1, sink.results.size());
  TEST_ASSERT_TRUE(sink.results.back().ok && sink.results.back().authenticated);
  TEST_ASSERT_EQUAL(0, plain->sent.size());
}

static void test_queued_doh_query_can_return_after_alternative_fails() {
  const upstream::ForwarderConfig cfg;
  upstream::ITransport* chain[] = {doh.get(), dot1.get(), plain.get()};
  fwd = std::make_unique<Forwarder>(cfg, chain, 3, fakeClock, fakeRandom, logger, sink);
  doh->mode = FakeTransport::Mode::kSilent;
  // Build two silence strikes, with DoT successfully answering the hedges.
  for (uint32_t i = 0; i + 1 < cfg.health.failuresToDown; ++i) {
    fwd->submit(i, query("hedged.example"));
    fakeClock.advanceMs(cfg.hedgeAfterMs);
    fwd->poll(0);
    fwd->poll(0);
  }
  dot1->close();
  dot1->mode = FakeTransport::Mode::kRefuseConnect;
  fwd->submit(10, query("third-silence.example"));
  fakeClock.advanceMs(cfg.hedgeAfterMs - 100);
  fwd->submit(11, query("queued.example"));  // hasn't been sent to DoH
  fakeClock.advanceMs(100);
  fwd->poll(0);  // third strike starts the check; both DoT connect attempts fail
  TEST_ASSERT_EQUAL(cfg.health.failuresToDown + 1, doh->sent.size());
  TEST_ASSERT_EQUAL(2, fwd->inFlight());  // check and token 11 still waiting
  for (const Result& r : sink.results) TEST_ASSERT_NOT_EQUAL_UINT32(11, r.token);
  // The check answers; the unsent client query can now use DoH.
  doh->mode = FakeTransport::Mode::kAnswer;
  doh->inbox.push_back(FakeTransport::defaultAnswer(doh->sent.back()));
  fwd->poll(0);
  fwd->poll(0);
  TEST_ASSERT_EQUAL_UINT32(11, sink.results.back().token);
  TEST_ASSERT_TRUE(sink.results.back().ok && sink.results.back().authenticated);
  TEST_ASSERT_EQUAL(0, fwd->inFlight());
  TEST_ASSERT_EQUAL(0, plain->sent.size());
}

static void test_hedge_keeps_waiting_when_doh_health_check_is_running() {
  const upstream::ForwarderConfig cfg;
  upstream::ITransport* chain[] = {doh.get(), dot1.get(), plain.get()};
  fwd = std::make_unique<Forwarder>(cfg, chain, 3, fakeClock, fakeRandom, logger, sink);
  doh->mode = FakeTransport::Mode::kSilent;
  for (uint32_t i = 0; i < cfg.health.failuresToDown; ++i) {
    fwd->submit(i, query("hedged.example"));
    fakeClock.advanceMs(cfg.hedgeAfterMs);
    fwd->poll(0);
    fwd->poll(0);
  }
  TEST_ASSERT_EQUAL(cfg.health.failuresToDown + 1, doh->sent.size());
  // DoT's reply arrives just after the hedge delay, but within the deadline.
  dot1->holdReplies = true;
  fwd->submit(10, query("slow-dot.example"));
  fakeClock.advanceMs(cfg.hedgeAfterMs);
  fwd->poll(0);
  fakeClock.advanceMs(100);
  dot1->release();
  fwd->poll(0);
  TEST_ASSERT_EQUAL_UINT32(10, sink.results.back().token);
  TEST_ASSERT_TRUE(sink.results.back().ok && sink.results.back().authenticated);
  TEST_ASSERT_EQUAL(cfg.health.failuresToDown + 1, doh->sent.size());
  TEST_ASSERT_EQUAL(0, plain->sent.size());
  TEST_ASSERT_EQUAL(1, fwd->inFlight());  // only the independent check remains
}

static void test_doh_hard_failures_still_enable_plain_fallback_after_slow_reply() {
  const upstream::ForwarderConfig cfg;
  upstream::ITransport* chain[] = {doh.get(), plain.get()};
  fwd = std::make_unique<Forwarder>(cfg, chain, 2, fakeClock, fakeRandom, logger, sink);
  doh->mode = FakeTransport::Mode::kSilent;
  fwd->submit(1, query("slow.example"));
  fakeClock.advanceMs(cfg.totalDeadlineMs);
  fwd->poll(0);
  doh->mode = FakeTransport::Mode::kRefuseConnect;
  for (uint32_t i = 0; i < cfg.health.failuresToDown; ++i) {
    fwd->submit(2 + i, query("failed.example"));
    fwd->poll(0);
    if (i + 1 < cfg.health.failuresToDown) TEST_ASSERT_FALSE(fwd->plainFallbackActive());
  }
  TEST_ASSERT_EQUAL(static_cast<int>(HealthState::kDown), static_cast<int>(fwd->upstreamStatus(0).state));
  TEST_ASSERT_TRUE(fwd->plainFallbackActive());
  TEST_ASSERT_EQUAL(1, plain->sent.size());
}

static void test_doh_hedges_stay_degraded_without_marking_down() {
  const upstream::ForwarderConfig cfg;
  upstream::ITransport* chain[] = {doh.get(), dot1.get(), plain.get()};
  fwd = std::make_unique<Forwarder>(cfg, chain, 3, fakeClock, fakeRandom, logger, sink);
  doh->holdReplies = true;
  for (int i = 0; i < 6; ++i) {
    fwd->submit(i, query("hedged.example"));
    fakeClock.advanceMs(cfg.hedgeAfterMs);
    fwd->poll(0);
    fwd->poll(0);
    TEST_ASSERT_FALSE(doh->held.empty());
    doh->held.pop_front();  // abandoned client response
    if (!doh->held.empty()) {
      fakeClock.advanceMs(2600);
      doh->release();
      fwd->poll(0);
    }
    TEST_ASSERT_EQUAL(0, fwd->inFlight());
  }
  TEST_ASSERT_EQUAL(8, doh->sent.size());
  TEST_ASSERT_EQUAL(6, dot1->sent.size());
  TEST_ASSERT_EQUAL(0, plain->sent.size());
  TEST_ASSERT_EQUAL(static_cast<int>(HealthState::kDegraded), static_cast<int>(fwd->upstreamStatus(0).state));
  TEST_ASSERT_EQUAL_UINT32(1, fwd->upstreamStatus(0).stats.failed);
}

static void test_unmatched_udp_reply_is_not_health_evidence() {
  const upstream::ForwarderConfig cfg;
  upstream::ITransport* chain[] = {plain.get()};
  fwd = std::make_unique<Forwarder>(cfg, chain, 1, fakeClock, fakeRandom, logger, sink);
  plain->mode = FakeTransport::Mode::kSilent;
  fwd->submit(1, query("silence.example"));
  fakeClock.advanceMs(1000);
  const uint16_t id = get16(plain->sent.front(), 0);
  plain->inbox.push_back(ResponseBuilder(id, "unrelated.example", dns::kTypeA).build());
  plain->inbox.push_back(ResponseBuilder(id ^ 1, "silence.example", dns::kTypeA).build());
  fwd->poll(0);
  TEST_ASSERT_EQUAL(0, sink.results.size());
  fakeClock.advanceMs(cfg.totalDeadlineMs);
  fwd->poll(0);
  TEST_ASSERT_EQUAL_UINT32(1, fwd->upstreamStatus(0).stats.failed);
  TEST_ASSERT_EQUAL(1, sink.results.size());
  TEST_ASSERT_FALSE(sink.results[0].ok);
}

static void test_all_replies_after_hedge_still_show_authenticated_upstream_alive() {
  dot1->holdReplies = true;
  // New queries every 500 ms, each primary response arriving at 1500 ms (after
  // the 1200 ms hedge). No primary response ever matches an active slot.
  for (int tick = 0; tick <= 65; ++tick) {
    if (tick <= 50 && tick % 5 == 0)
      TEST_ASSERT_TRUE(fwd->submit(tick, query("late" + std::to_string(tick) + ".example")));
    if (tick >= 15 && tick % 5 == 0 && !dot1->held.empty()) {
      dot1->inbox.push_back(dot1->held.front());
      dot1->held.pop_front();
    }
    fwd->poll(0);
    fakeClock.advanceMs(100);
  }
  TEST_ASSERT_EQUAL(11, dot1->sent.size());
  TEST_ASSERT_EQUAL(11, dot2->sent.size());
  TEST_ASSERT_EQUAL(11, sink.results.size());
  for (const Result& r : sink.results) TEST_ASSERT_TRUE(r.ok && r.authenticated);
  TEST_ASSERT_EQUAL_UINT32(0, fwd->upstreamStatus(0).stats.ok);
  TEST_ASSERT_EQUAL_UINT32(1, fwd->upstreamStatus(0).stats.failed);  // first hedge sees no reply yet
  TEST_ASSERT_NOT_EQUAL(static_cast<int>(HealthState::kDown), static_cast<int>(fwd->upstreamStatus(0).state));
  TEST_ASSERT_EQUAL(0, plain->sent.size());
}

static void test_doh_too_big_keeps_connection_for_queued_query() {
  upstream::ITransport* chain[] = {doh.get()};
  fwd =
      std::make_unique<Forwarder>(upstream::ForwarderConfig{}, chain, 1, fakeClock, fakeRandom, logger, sink);
  doh->responder = [](const Bytes& q) {
    Bytes r = FakeTransport::defaultAnswer(q);
    dns::Query parsed;
    dns::parseQuery(q.data(), q.size(), parsed);
    if (std::string(parsed.qname) == "big.example") r.resize(Forwarder::kMaxAnswer + 100, 0);
    return r;
  };
  fwd->submit(1, query("big.example"));
  fwd->submit(2, query("small.example"));
  TEST_ASSERT_EQUAL(1, doh->sent.size());
  fwd->poll(0);
  fwd->poll(0);
  TEST_ASSERT_EQUAL(2, sink.results.size());
  TEST_ASSERT_FALSE(sink.results[0].ok);
  TEST_ASSERT_TRUE(sink.results[1].ok);
  TEST_ASSERT_EQUAL(1, doh->connects);
  TEST_ASSERT_EQUAL(0, doh->closes);
  TEST_ASSERT_TRUE(doh->connected());
  TEST_ASSERT_EQUAL_UINT32(0, fwd->upstreamStatus(0).stats.failed);
}

static void test_doh_bad_probe_keeps_connection() {
  upstream::ITransport* chain[] = {doh.get()};
  fwd =
      std::make_unique<Forwarder>(upstream::ForwarderConfig{}, chain, 1, fakeClock, fakeRandom, logger, sink);
  doh->responder = [](const Bytes& q) {
    Bytes r = FakeTransport::defaultAnswer(q);
    r.resize(Forwarder::kMaxAnswer + 100, 0);
    return r;
  };
  TEST_ASSERT_TRUE(fwd->startProbe(query("probe.example")));
  fwd->poll(0);
  TEST_ASSERT_EQUAL(static_cast<int>(upstream::ProbeResult::kBadReply),
                    static_cast<int>(fwd->upstreamStatus(0).probe.result));
  TEST_ASSERT_TRUE(doh->connected());
  TEST_ASSERT_EQUAL(0, doh->closes);
}

static void test_idle_connections_are_closed_before_the_server_does() {
  fwd->submit(1, query("a.example"));
  fwd->poll(0);
  TEST_ASSERT_TRUE(dot1->connected());
  fakeClock.advanceMs(8999);
  fwd->poll(0);
  TEST_ASSERT_TRUE(dot1->connected());
  fakeClock.advanceMs(1);
  fwd->poll(0);
  TEST_ASSERT_FALSE(dot1->connected());
  fwd->submit(2, query("b.example"));  // reconnects lazily
  fwd->poll(0);
  TEST_ASSERT_EQUAL(2, dot1->connects);
  TEST_ASSERT_EQUAL(2, sink.results.size());
}

static void test_reply_flood_cannot_trap_poll() {
  // 1000 forged/unmatched replies queued ahead of the real answer: poll() must return
  // after a bounded amount of work, and the real answer still arrives eventually.
  dot1->holdReplies = true;
  fwd->submit(1, query("flood.example"));
  for (int i = 0; i < 1000; i++)
    dot1->inbox.push_back(ResponseBuilder(static_cast<uint16_t>(i), "junk.example", 1).build());
  dot1->release();
  fwd->poll(0);
  TEST_ASSERT_EQUAL(1001 - Forwarder::kMaxRepliesPerPoll, dot1->inbox.size());
  for (int i = 0; i < 20 && sink.results.empty(); i++) fwd->poll(0);
  TEST_ASSERT_EQUAL(1, sink.results.size());
  TEST_ASSERT_TRUE(sink.results[0].ok);
}

static void test_slow_failing_connects_respect_the_blocking_budget() {
  // Each failed connect "takes" 3 s. One call may only start a connect if it still
  // fits in maxBlockingMs (4 s), so no single call blocks long enough to trip the
  // 5 s task watchdog; the remaining upstreams are tried on later polls.
  downAll(*dot1);
  downAll(*dot2);
  downAll(*doh);
  for (FakeTransport* t : {dot1.get(), dot2.get(), doh.get()})
    t->onConnect = [] { fakeClock.advanceMs(3000); };
  uint64_t t0 = fakeClock.monotonicMs();
  fwd->submit(1, query("slow-net.example"));
  TEST_ASSERT_EQUAL(1, dot1->connects);
  TEST_ASSERT_EQUAL(0, dot2->connects);
  TEST_ASSERT_TRUE(fakeClock.monotonicMs() - t0 <= 4000);
  t0 = fakeClock.monotonicMs();
  fwd->poll(0);
  TEST_ASSERT_EQUAL(0, dot2->connects);  // the first attempt used up the query deadline
  TEST_ASSERT_EQUAL(0, doh->connects);
  TEST_ASSERT_TRUE(fakeClock.monotonicMs() - t0 <= 4000);
  // The client gets SERVFAIL without wasting another 3 s connecting.
  TEST_ASSERT_EQUAL(1, sink.results.size());
  TEST_ASSERT_FALSE(sink.results[0].ok);
}

static void test_successful_connect_after_deadline_does_not_send_expired_query() {
  const upstream::ForwarderConfig cfg;
  // A full handshake may take up to 3 s, longer than the 2.5 s lookup deadline.
  // Keep the connection for the next client, but never send the expired question.
  fakeClock.advanceMs(cfg.idleCloseMs + 1);
  dot1->onConnect = [&] { fakeClock.advanceMs(cfg.totalDeadlineMs + 100); };
  TEST_ASSERT_TRUE(fwd->submit(1, query("expired.example")));
  fwd->poll(0);
  TEST_ASSERT_EQUAL(0, dot1->sent.size());
  TEST_ASSERT_EQUAL(1, sink.results.size());
  TEST_ASSERT_FALSE(sink.results[0].ok);
  TEST_ASSERT_EQUAL_UINT32(0, fwd->upstreamStatus(0).stats.failed);
  TEST_ASSERT_TRUE(dot1->connected());
  fwd->submit(2, query("next.example"));
  fwd->poll(0);
  TEST_ASSERT_EQUAL(1, dot1->connects);
  TEST_ASSERT_EQUAL(1, dot1->sent.size());
  TEST_ASSERT_EQUAL(2, sink.results.size());
  TEST_ASSERT_TRUE(sink.results.back().ok);
}

static void test_a_down_upstream_says_when_it_will_be_tried_again() {
  // After an outage the first upstream answers, and the others stay down until somebody needs them.
  TEST_ASSERT_FALSE(fwd->upstreamStatus(0).retryDue);  // unknown, nothing to try again
  downAll(*dot1);
  for (uint32_t i = 0; i < 3; i++) {
    fwd->submit(i, query("f" + std::to_string(i) + ".example"));
    fwd->poll(0);
  }
  upstream::UpstreamStatus st = fwd->upstreamStatus(0);
  TEST_ASSERT_TRUE(st.state == HealthState::kDown);
  TEST_ASSERT_FALSE(st.retryDue);
  fakeClock.advanceMs(st.backoffMs / 2);
  TEST_ASSERT_FALSE(fwd->upstreamStatus(0).retryDue);
  fakeClock.advanceMs(st.backoffMs);  // with the jitter
  st = fwd->upstreamStatus(0);
  TEST_ASSERT_TRUE(st.state == HealthState::kDown);  // only shown: the health logic is the same
  TEST_ASSERT_TRUE(st.retryDue);
  TEST_ASSERT_FALSE(fwd->upstreamStatus(1).retryDue);
  dot1->mode = FakeTransport::Mode::kAnswer;
  fwd->submit(9, query("back.example"));
  fwd->poll(0);
  TEST_ASSERT_TRUE(fwd->upstreamStatus(0).state == HealthState::kUp);
  TEST_ASSERT_FALSE(fwd->upstreamStatus(0).retryDue);
}

static void test_a_query_that_waited_too_long_is_not_tried() {
  // Also not over an open connection: at 5 s its client has given up.
  fwd->submit(0, query("open.example"));
  fwd->poll(0);
  TEST_ASSERT_TRUE(sink.results.at(0).ok);
  for (const uint32_t age : {5000u, 15000u}) {
    sink.results.clear();
    TEST_ASSERT_TRUE(fwd->submit(1, query("old.example"), age));
    TEST_ASSERT_EQUAL(1, sink.results.size());
    TEST_ASSERT_FALSE(sink.results[0].ok);
  }
  TEST_ASSERT_EQUAL(0, fwd->inFlight());
  TEST_ASSERT_EQUAL(1, dot1->sent.size());
  sink.results.clear();
  fwd->submit(1, query("just.example"), 4999);
  fwd->poll(0);
  TEST_ASSERT_TRUE(sink.results.at(0).ok);
}

static void test_no_connect_for_a_query_older_than_4_s() {
  fwd->submit(1, query("old.example"), 4000);
  TEST_ASSERT_EQUAL(1, sink.results.size());  // at once, not only at 5 s
  TEST_ASSERT_FALSE(sink.results[0].ok);
  TEST_ASSERT_EQUAL(0, fwd->inFlight());
  fakeClock.advanceMs(2000);
  fwd->poll(0);
  TEST_ASSERT_EQUAL(1, sink.results.size());
  for (const FakeTransport* t : {dot1.get(), dot2.get(), doh.get(), plain.get()})
    TEST_ASSERT_EQUAL(0, t->connects);
  for (size_t i = 0; i < 4; i++) {
    TEST_ASSERT_EQUAL_UINT32(0, fwd->upstreamStatus(i).stats.failed);
    TEST_ASSERT_TRUE(fwd->upstreamStatus(i).state == HealthState::kUnknown);
  }
  TEST_ASSERT_FALSE(fwd->plainFallbackActive());
  fwd->submit(2, query("just.example"), 3999);
  fwd->poll(0);
  TEST_ASSERT_EQUAL(1, dot1->connects);
  TEST_ASSERT_TRUE(sink.results.at(1).ok);
}

static void test_a_query_that_gets_too_old_while_it_waits_for_a_connect_fails_at_once() {
  // Its first connect takes it over the limit: no second one, and only the first upstream is blamed.
  downAll(*dot1);
  dot1->onConnect = [] { fakeClock.advanceMs(1003); };
  fwd->submit(1, query("waiting.example"), 3500);
  TEST_ASSERT_EQUAL(1, sink.results.size());
  TEST_ASSERT_FALSE(sink.results[0].ok);
  TEST_ASSERT_EQUAL(0, fwd->inFlight());
  TEST_ASSERT_EQUAL(0, dot2->connects);
  TEST_ASSERT_EQUAL_UINT32(1, fwd->upstreamStatus(0).stats.failed);
  TEST_ASSERT_EQUAL_UINT32(0, fwd->upstreamStatus(1).stats.failed);
}

static void test_an_old_query_takes_the_connection_that_is_open() {
  downAll(*dot1);
  fwd->submit(1, query("open.example"));  // over the second one
  fwd->poll(0);
  TEST_ASSERT_TRUE(sink.results.at(0).ok);
  TEST_ASSERT_TRUE(fwd->upstreamStatus(0).state == HealthState::kDegraded);  // still the first choice
  fwd->submit(2, query("old.example"), 4500);
  fwd->poll(0);
  TEST_ASSERT_TRUE(sink.results.at(1).ok);
  TEST_ASSERT_EQUAL(1, dot1->connects);
  TEST_ASSERT_EQUAL_UINT32(1, fwd->upstreamStatus(0).stats.failed);
}

static void test_an_old_query_does_not_leave_its_connection_for_a_new_one() {
  // It is asked over the open connection, and hedging would need a connect.
  fwd->submit(1, query("open.example"));
  fwd->poll(0);
  dot1->holdReplies = true;
  fwd->submit(2, query("slow.example"), 3000);
  fakeClock.advanceMs(1300);
  fwd->poll(0);
  TEST_ASSERT_EQUAL(1, sink.results.size());
  TEST_ASSERT_EQUAL(0, dot2->connects);
  dot1->release();
  fwd->poll(0);
  TEST_ASSERT_EQUAL(2, sink.results.size());
  TEST_ASSERT_TRUE(sink.results[1].ok);
}

static void test_skipping_a_connect_leaves_a_down_upstream_down() {
  downAll(*dot1);
  for (uint32_t i = 0; i < 3; i++) {
    fwd->submit(i, query("f" + std::to_string(i) + ".example"));
    fwd->poll(0);
  }
  TEST_ASSERT_TRUE(fwd->upstreamStatus(0).state == HealthState::kDown);
  fakeClock.advanceMs(2000);  // its retry is due
  fwd->submit(9, query("old.example"), 4500);
  fwd->poll(0);
  TEST_ASSERT_TRUE(sink.results.back().ok);
  TEST_ASSERT_TRUE(fwd->upstreamStatus(0).state == HealthState::kDown);
}

static void test_an_old_query_still_goes_to_plain_dns() {
  // Plain UDP has no connect that could block, so the limit isn't for it.
  downAll(*dot1);
  downAll(*dot2);
  downAll(*doh);
  for (uint32_t i = 0; i < 3; i++) fwd->submit(i, query("f" + std::to_string(i) + ".example"));
  for (int i = 0; i < 3; i++) fwd->poll(0);
  for (size_t i = 0; i < 3; i++) TEST_ASSERT_TRUE(fwd->upstreamStatus(i).state == HealthState::kDown);
  TEST_ASSERT_FALSE(plain->connected());  // closed once idle: the next one needs a new socket
  sink.results.clear();
  const int connects = plain->connects;
  fwd->submit(9, query("old.example"), 4500);
  fwd->poll(0);
  TEST_ASSERT_EQUAL(1, sink.results.size());
  TEST_ASSERT_TRUE(sink.results[0].ok);
  TEST_ASSERT_FALSE(sink.results[0].authenticated);
  TEST_ASSERT_EQUAL(connects + 1, plain->connects);
}

static void test_a_query_that_waited_has_the_rest_of_its_time() {
  fwd->submit(1, query("open.example"));
  fwd->poll(0);
  TEST_ASSERT_TRUE(sink.results.at(0).ok);
  fwd->submit(2, query("waited.example"), 4000);
  fwd->poll(0);
  TEST_ASSERT_TRUE(sink.results.at(1).ok);  // over the open connection
  dot1->mode = FakeTransport::Mode::kSilent;
  fwd->submit(3, query("silent.example"), 4000);
  fakeClock.advanceMs(999);
  fwd->poll(0);
  TEST_ASSERT_EQUAL(2, sink.results.size());
  fakeClock.advanceMs(1);
  fwd->poll(0);
  TEST_ASSERT_EQUAL(3, sink.results.size());
  TEST_ASSERT_FALSE(sink.results[2].ok);
  TEST_ASSERT_EQUAL_UINT32(0, fwd->upstreamStatus(0).stats.failed);  // too little time to blame it
}

static void test_a_query_that_did_not_wait_has_the_whole_deadline() {
  const upstream::ForwarderConfig cfg;
  for (FakeTransport* t : {dot1.get(), dot2.get(), doh.get()}) t->mode = FakeTransport::Mode::kSilent;
  // A short wait costs nothing either.
  for (const uint32_t age : {0u, 1500u}) {
    sink.results.clear();
    fwd->submit(1, query("silent.example"), age);
    fakeClock.advanceMs(cfg.totalDeadlineMs - 1);
    fwd->poll(0);
    TEST_ASSERT_EQUAL(0, sink.results.size());
    fakeClock.advanceMs(1);
    fwd->poll(0);
    TEST_ASSERT_EQUAL(1, sink.results.size());
  }
}

// Queries that arrived together, taken from the queue as dns_up does it: one submit(), then a
// poll(). Returns how long each took.
static std::vector<uint32_t> drainQueue(uint32_t queries) {
  const uint64_t arrival = fakeClock.monotonicMs();
  std::vector<uint32_t> took(queries);
  size_t seen = 0;
  const auto note = [&] {
    for (; seen < sink.results.size(); seen++)
      took[sink.results[seen].token] = static_cast<uint32_t>(fakeClock.monotonicMs() - arrival);
  };
  for (uint32_t i = 0; i < queries; i++) {
    fwd->submit(i, query("q" + std::to_string(i) + ".example"),
                static_cast<uint32_t>(fakeClock.monotonicMs() - arrival));
    note();
    fwd->poll(0);
    note();
  }
  for (int i = 0; i < 1000 && seen < queries; i++) {
    fakeClock.advanceMs(10);
    fwd->poll(0);
    note();
  }
  TEST_ASSERT_EQUAL(queries, seen);
  return took;
}

static void test_queued_queries_fail_in_time_while_no_upstream_can_be_reached() {
  // Seen on the board during an outage: SERVFAIL after up to 14 s, because each query in the queue
  // got the whole deadline only when its turn came.
  const upstream::ForwarderConfig cfg;
  constexpr uint32_t kConnectMs = 1003;             // no answer to the SYN (kTcpConnectMs in TlsStream)
  std::vector<std::unique_ptr<FakeTransport>> six;  // as many as the default chain has encrypted ones
  std::vector<upstream::ITransport*> chain;
  for (int i = 0; i < 6; i++) {
    six.push_back(std::make_unique<FakeTransport>("dot", TransportKind::kDoT, true, true));
    downAll(*six.back());
    six.back()->onConnect = [] { fakeClock.advanceMs(kConnectMs); };
    chain.push_back(six.back().get());
  }
  fwd = std::make_unique<Forwarder>(cfg, chain.data(), chain.size(), fakeClock, fakeRandom, logger, sink);
  for (const uint32_t ms : drainQueue(10))  // one connect in submit() and one in poll() may be running
    TEST_ASSERT_LESS_OR_EQUAL_UINT32(4000 + 2 * kConnectMs, ms);
  for (const Result& r : sink.results) TEST_ASSERT_FALSE(r.ok);
  fwd.reset();  // before its transports
}

static void test_a_burst_is_answered_although_the_first_upstream_is_dead() {
  // After a quiet time no connection is open. The first upstream doesn't answer the SYN, and the
  // second one needs a full handshake: its connection is open after the first connects, when the rest
  // of the queue is over 4 s old.
  for (const uint32_t burst : {5u, 10u, 20u}) {
    setUp();
    downAll(*dot1);
    dot1->onConnect = [] { fakeClock.advanceMs(1003); };
    dot2->onConnect = [] { fakeClock.advanceMs(1500); };
    const std::vector<uint32_t> took = drainQueue(burst);
    size_t ok = 0;
    for (const Result& r : sink.results) ok += r.ok;
    TEST_ASSERT_EQUAL(burst - 1, ok);  // the first one paid for both connects
    TEST_ASSERT_GREATER_THAN_UINT32(4000, took.back());
    TEST_ASSERT_LESS_THAN_UINT32(5000, took.back());
    TEST_ASSERT_EQUAL(1, dot2->connects);
  }
}

static void test_queries_behind_a_slow_handshake_are_still_answered() {
  // A slow line: the first one runs out of time, the others need the connection it made.
  dot1->onConnect = [] { fakeClock.advanceMs(2800); };
  drainQueue(6);
  for (const Result& r : sink.results) TEST_ASSERT_EQUAL(r.token != 0, r.ok);
  TEST_ASSERT_EQUAL(1, dot1->connects);
}

static void test_deadline_does_not_blame_an_upstream_that_had_no_time_to_answer() {
  // Found on hardware: a blackholed primary used up most of each query's 2.5 s budget
  // in its connect timeout, the query then reached the healthy secondary with ~0.1 s
  // left, and the expired deadline was blamed on the secondary, marking it down too
  // (about 30 s of SERVFAIL). Only blame an upstream given at least hedgeAfterMs.
  downAll(*dot1);
  dot1->onConnect = [] { fakeClock.advanceMs(2400); };
  dot2->holdReplies = true;  // healthy, but its reply has not arrived yet
  fwd->submit(1, query("late.example"));
  fwd->poll(0);                             // the retry waits for the next call (blocking budget)
  TEST_ASSERT_EQUAL(1, dot2->sent.size());  // rerouted after the failed connect
  fakeClock.advanceMs(200);                 // past the deadline, 0.2 s after sending
  fwd->poll(0);
  TEST_ASSERT_EQUAL(1, sink.results.size());
  TEST_ASSERT_FALSE(sink.results[0].ok);  // the client still gets SERVFAIL
  TEST_ASSERT_EQUAL(static_cast<int>(HealthState::kDegraded), static_cast<int>(fwd->upstreamStatus(0).state));
  TEST_ASSERT_EQUAL_UINT32(0, fwd->upstreamStatus(1).stats.failed);  // secondary not blamed
  TEST_ASSERT_NOT_EQUAL(static_cast<int>(HealthState::kDegraded),
                        static_cast<int>(fwd->upstreamStatus(1).state));
}

static void test_deadline_blames_an_upstream_that_had_time_to_answer() {
  dot1->mode = FakeTransport::Mode::kSilent;  // connected, never answers
  dot2->mode = doh->mode = FakeTransport::Mode::kSilent;
  fwd->submit(2, query("silent.example"));
  for (int i = 0; i < 30; i++) {
    fakeClock.advanceMs(100);
    fwd->poll(0);
  }
  TEST_ASSERT_EQUAL(1, sink.results.size());
  TEST_ASSERT_FALSE(sink.results[0].ok);
  uint32_t failed = 0;
  for (int u = 0; u < 3; u++) failed += fwd->upstreamStatus(u).stats.failed;
  TEST_ASSERT_TRUE(failed >= 2);  // the hedge blamed the first, the deadline the second
}

static void test_failed_doh_does_not_reconnect_for_each_queued_query() {
  // Found on hardware: DoH sends one request at a time, so further queries queue
  // behind it, already assigned to it. When its connection failed, only the in-flight
  // query was rerouted; each queued one then opened its own doomed connection to the
  // failed server (14 failed TLS attempts in ~1 s).
  downAll(*dot1);
  downAll(*dot2);
  for (int i = 0; i < 3; i++) {  // take both DoT upstreams Down
    fwd->submit(100 + i, query("warm" + std::to_string(i) + ".example"));
    fwd->poll(0);
  }
  sink.results.clear();
  doh->sent.clear();
  doh->holdReplies = true;
  for (int i = 0; i < 3; i++) fwd->submit(i, query("q" + std::to_string(i) + ".example"));
  TEST_ASSERT_EQUAL(1, doh->sent.size());  // one in flight, two queued behind it
  const int connectsBefore = doh->connects;
  doh->mode = FakeTransport::Mode::kCloseAfterSend;  // the connection dies
  fwd->poll(0);
  TEST_ASSERT_EQUAL(connectsBefore, doh->connects);  // no reconnect per queued query
  TEST_ASSERT_EQUAL(1, doh->sent.size());
  TEST_ASSERT_EQUAL(3, sink.results.size());  // all three answered (SERVFAIL), none stuck
  TEST_ASSERT_EQUAL(0, fwd->inFlight());
}

// --- local internet outage (all upstreams fail at once) --------------------------------

static FakeTransport* const* allTransports() {
  static FakeTransport* t[4];
  t[0] = dot1.get(), t[1] = dot2.get(), t[2] = doh.get(), t[3] = plain.get();
  return t;
}

// Drives queries until every upstream is Down (what an ISP outage does).
static void takeEverythingDown() {
  for (int i = 0; i < 4; i++) downAll(*allTransports()[i]);
  for (int i = 0; i < 12; i++) {
    fwd->submit(500 + i, query("outage" + std::to_string(i) + ".example"));
    fwd->poll(0);
    fakeClock.advanceMs(200);
  }
  for (int u = 0; u < 4; u++)
    TEST_ASSERT_EQUAL_MESSAGE(static_cast<int>(HealthState::kDown),
                              static_cast<int>(fwd->upstreamStatus(u).state), allTransports()[u]->name());
}

static void test_outage_keeps_probing_often_so_recovery_is_fast() {
  // Found on hardware: during an ISP outage every upstream backed off towards 5 min,
  // so lookups kept failing for minutes after the internet was back.
  const upstream::ForwarderConfig cfg;
  takeEverythingDown();
  for (int i = 0; i < 40; i++) {  // a long outage: many more failed probes
    fakeClock.advanceMs(cfg.outageProbeMs + 2000);
    fwd->submit(600 + i, query("still-down" + std::to_string(i) + ".example"));
    fwd->poll(0);
  }
  for (FakeTransport* t : {dot1.get(), dot2.get(), doh.get(), plain.get()})
    t->mode = FakeTransport::Mode::kAnswer;
  fakeClock.advanceMs(cfg.outageProbeMs + 2000);  // internet back: next probe is due
  sink.results.clear();
  fwd->submit(700, query("back.example"));
  fwd->poll(0);
  TEST_ASSERT_EQUAL(1, sink.results.size());
  TEST_ASSERT_TRUE(sink.results[0].ok);
  TEST_ASSERT_TRUE(sink.results[0].authenticated);  // encrypted again, not plain
}

static void test_unreachable_when_every_usable_upstream_is_down() {
  TEST_ASSERT_FALSE(fwd->unreachable());  // nothing known yet
  for (FakeTransport* t : {dot1.get(), dot2.get(), doh.get()}) downAll(*t);
  for (int i = 0; i < 8; i++) {
    fwd->submit(i, query("a" + std::to_string(i) + ".example"));
    fwd->poll(0);
  }
  TEST_ASSERT_TRUE(fwd->plainFallbackActive());
  TEST_ASSERT_FALSE(fwd->unreachable());  // plain DNS answers
  plain->close();
  takeEverythingDown();
  TEST_ASSERT_TRUE(fwd->unreachable());
  TEST_ASSERT_TRUE(sink.lastFailure == upstream::Failure::kNoAnswer);
  fakeClock.advanceMs(OutageDetector::kEvidenceMs);  // nobody asked, so nobody tried
  TEST_ASSERT_FALSE(fwd->unreachable());
  fwd->submit(600, query("still-down.example"));
  TEST_ASSERT_TRUE(fwd->unreachable());
  dot1->mode = FakeTransport::Mode::kAnswer;
  fakeClock.advanceMs(12000);
  fwd->submit(601, query("back.example"));
  fwd->poll(0);
  TEST_ASSERT_TRUE(sink.results.back().ok);
  TEST_ASSERT_FALSE(fwd->unreachable());
}

static void test_what_counts_as_an_outage() {
  OutageDetector d(6);
  const auto lost = [&](int u, uint64_t at) { d.onConnectFailed(u, at); };
  // One lost packet: one connect fails, the next one works.
  lost(0, 1000);
  d.onLookupFailed();
  TEST_ASSERT_FALSE(d.outage(1000));
  d.onHandshake();
  lost(1, 9000);
  d.onLookupFailed();
  TEST_ASSERT_FALSE(d.outage(9000));
  // One upstream that is gone, however often.
  for (uint64_t t = 10000; t < 20000; t += 1000) lost(1, t), d.onLookupFailed();
  TEST_ASSERT_FALSE(d.outage(20000));
  // Another one too. It stays until something answers: a handshake isn't an answer.
  lost(2, 20000);
  TEST_ASSERT_TRUE(d.outage(20000));
  d.onHandshake();
  TEST_ASSERT_TRUE(d.outage(20000 + OutageDetector::kEvidenceMs - 1));
  TEST_ASSERT_FALSE(d.outage(20000 + OutageDetector::kEvidenceMs));
  d.onReply();
  TEST_ASSERT_FALSE(d.outage(20000));
  // All at once, for less than a second; and no lookup that failed.
  for (int u = 0; u < 6; u++) lost(u, 30000 + 10 * u);
  d.onLookupFailed();
  TEST_ASSERT_FALSE(d.outage(30100));
  d.onReply();
  lost(0, 40000), lost(1, 42000);
  TEST_ASSERT_FALSE(d.outage(42000));
  d.onLookupFailed();
  TEST_ASSERT_TRUE(d.outage(42000));
  // What is half a minute old doesn't add to what is new.
  d.onReply();
  lost(0, 50000);
  d.onLookupFailed();
  lost(1, 50000 + OutageDetector::kEvidenceMs);
  d.onLookupFailed();
  TEST_ASSERT_FALSE(d.outage(50000 + OutageDetector::kEvidenceMs));
}

static void test_silence_is_an_outage_only_with_a_check() {
  OutageDetector d(6), one(1);
  d.onSilence(0, 1000);
  d.onLookupFailed();
  TEST_ASSERT_FALSE(d.suspected(1000));
  one.onSilence(0, 1000);
  one.onLookupFailed();
  TEST_ASSERT_TRUE(one.suspected(1000));
  d.onSilence(1, 2500);
  TEST_ASSERT_TRUE(d.suspected(2500));
  TEST_ASSERT_FALSE(d.outage(2500));
  d.onCheckSilent(1, 4000);
  TEST_ASSERT_TRUE(d.outage(4000));
  d.onReply();
  d.onCheckSilent(1, 5000);  // the lookups work again: one lost check is nothing
  TEST_ASSERT_FALSE(d.outage(5000));
}

// Everything is connected and silent for one name; our own check tells whose fault it is.
static void test_a_check_of_our_own_tells_a_dead_name_from_an_outage() {
  for (const bool outage : {false, true}) {
    setUp();
    for (FakeTransport* t : {dot1.get(), dot2.get(), doh.get()})
      t->responder = [outage](const Bytes& q) {
        dns::Query p;
        dns::parseQuery(q.data(), q.size(), p);
        return outage || std::string(p.qname) != "example.com" ? Bytes{} : FakeTransport::defaultAnswer(q);
      };
    fwd->setAllowPlainFallback(false);
    for (int i = 0; i < 4; i++) {
      fwd->submit(i, query("dead.example"));
      for (int k = 0; k < 30; k++) {
        fwd->poll(0);
        fakeClock.advanceMs(100);
        if (!outage) TEST_ASSERT_FALSE(fwd->unreachable());
      }
    }
    TEST_ASSERT_EQUAL(outage, fwd->unreachable());
    for (const auto& t : {dot1.get(), dot2.get(), doh.get()})
      TEST_ASSERT_TRUE(fwd->upstreamStatus(0).probe.result == upstream::ProbeResult::kNone &&
                       t);  // not a test of the dashboard
    for (const Result& r : sink.results) TEST_ASSERT_FALSE(r.ok);
  }
}

static void test_checks_during_an_outage_only_while_somebody_asks() {
  takeEverythingDown();
  TEST_ASSERT_TRUE(fwd->unreachable());
  const auto connects = [] { return dot1->connects + dot2->connects + doh->connects; };
  const auto idle = [](uint32_t ms) {
    for (uint32_t t = 0; t < ms; t += 500) {
      fakeClock.advanceMs(500);
      fwd->poll(0);
    }
  };
  const int plainBefore = plain->connects;
  int before = connects();
  idle(20000);
  TEST_ASSERT_TRUE(connects() - before >= 5 && connects() - before <= 7);  // every 3 s, in turn
  TEST_ASSERT_TRUE(dot1->connects && dot2->connects && doh->connects);
  TEST_ASSERT_TRUE(plain->connects - plainBefore >= 5);  // it is in use: in between
  idle(20000);
  before = connects();
  idle(60000);
  TEST_ASSERT_EQUAL(before, connects());
  // And one that works ends it, without a lookup.
  takeEverythingDown();
  dot2->mode = FakeTransport::Mode::kAnswer;
  idle(12000);
  TEST_ASSERT_FALSE(fwd->unreachable());
  TEST_ASSERT_TRUE(fwd->upstreamStatus(1).state == upstream::HealthState::kUnknown);
  const size_t n = sink.results.size();
  fwd->submit(900, query("back.example"));
  fwd->poll(0);
  TEST_ASSERT_EQUAL(n + 1, sink.results.size());
  TEST_ASSERT_TRUE(sink.results.back().ok);
}

static void test_recovery_after_outage_resets_the_others_to_unknown() {
  takeEverythingDown();
  for (FakeTransport* t : {dot1.get(), dot2.get(), doh.get(), plain.get()})
    t->mode = FakeTransport::Mode::kAnswer;
  fakeClock.advanceMs(upstream::ForwarderConfig{}.outageProbeMs + 2000);
  fwd->submit(800, query("first.example"));
  fwd->poll(0);
  TEST_ASSERT_EQUAL(static_cast<int>(HealthState::kUp), static_cast<int>(fwd->upstreamStatus(0).state));
  for (int u = 1; u < 4; u++)  // not tried since the outage: "unknown", not a stale "down"
    TEST_ASSERT_EQUAL_MESSAGE(static_cast<int>(HealthState::kUnknown),
                              static_cast<int>(fwd->upstreamStatus(u).state), allTransports()[u]->name());
  TEST_ASSERT_EQUAL(1, logger.count(hal::LogLevel::kInfo, "connectivity restored"));
}

static void test_one_dead_provider_still_backs_off_normally() {
  // Only the primary is down; the others answer. That is the provider's problem, not
  // ours: its backoff keeps growing and the healthy upstream's successes don't reset it.
  downAll(*dot1);
  for (int i = 0; i < 3; i++) {
    fwd->submit(900 + i, query("p" + std::to_string(i) + ".example"));
    fwd->poll(0);
  }
  TEST_ASSERT_EQUAL(static_cast<int>(HealthState::kDown), static_cast<int>(fwd->upstreamStatus(0).state));
  uint32_t lastBackoff = 0;
  for (int probe = 0; probe < 6; probe++) {
    fakeClock.advanceMs(fwd->upstreamStatus(0).backoffMs + fwd->upstreamStatus(0).backoffMs / 4 + 10);
    fwd->submit(950 + probe, query("probe" + std::to_string(probe) + ".example"));
    fwd->poll(0);
    TEST_ASSERT_EQUAL(static_cast<int>(HealthState::kDown), static_cast<int>(fwd->upstreamStatus(0).state));
    TEST_ASSERT_TRUE(fwd->upstreamStatus(0).backoffMs > lastBackoff);  // 2, 4, 8 ... s
    lastBackoff = fwd->upstreamStatus(0).backoffMs;
  }
  TEST_ASSERT_TRUE(lastBackoff > upstream::ForwarderConfig{}.outageProbeMs);  // not capped
  TEST_ASSERT_EQUAL(0, logger.count(hal::LogLevel::kInfo, "connectivity restored"));
}

static void test_plain_upstream_state_isnt_left_stale_after_encrypted_returns() {
  // Found on hardware: after an outage, queries sent to plain DNS during the outage
  // timed out just after recovery and marked it "down". Plain DNS is only used while
  // every encrypted upstream is down, so nothing ever retried it: it showed "down"
  // forever. Plain upstreams are only judged while plain fallback is in use, and go
  // back to "unknown" when encrypted DNS returns.
  downAll(*dot1);
  downAll(*dot2);
  downAll(*doh);
  for (int i = 0; i < 5; i++) {  // all encrypted Down: plain fallback starts
    fwd->submit(i, query("e" + std::to_string(i) + ".example"));
    fwd->poll(0);
  }
  TEST_ASSERT_TRUE(fwd->plainFallbackActive());
  plain->holdReplies = true;  // the next plain answer never arrives (outage)
  fwd->submit(50, query("in-flight.example"));
  fwd->poll(0);
  TEST_ASSERT_EQUAL(1, fwd->inFlight());
  dot1->mode = FakeTransport::Mode::kAnswer;  // encrypted DNS is back
  fakeClock.advanceMs(1300);
  fwd->submit(51, query("encrypted-again.example"));
  fwd->poll(0);
  TEST_ASSERT_FALSE(fwd->plainFallbackActive());
  TEST_ASSERT_EQUAL(static_cast<int>(HealthState::kUnknown), static_cast<int>(fwd->upstreamStatus(3).state));
  fakeClock.advanceMs(1500);  // the plain query from before now times out
  fwd->poll(0);
  TEST_ASSERT_EQUAL(0, fwd->inFlight());
  TEST_ASSERT_EQUAL(static_cast<int>(HealthState::kUnknown), static_cast<int>(fwd->upstreamStatus(3).state));
}

// --- slow authoritative servers must not take encrypted DNS down ------------------

static void test_a_burst_of_stuck_queries_counts_as_one_failure() {
  // Audit 2026-11: a web page can embed ~15 images on random subdomains of a domain
  // whose nameservers answer after > 2.5 s. Every one of those queries hedged and then
  // hit its deadline, each blamed separately: the upstreams went Down one after another
  // with growing backoffs and the LAN fell back to plain DNS for minutes. Queries that
  // get stuck together are one piece of evidence, not fifteen.
  dot1->holdReplies = dot2->holdReplies = doh->holdReplies = true;
  for (int i = 0; i < 15; i++) fwd->submit(i, query("r" + std::to_string(i) + ".slow.example"));
  for (int step = 0; step < 30; step++) {
    fakeClock.advanceMs(100);
    fwd->poll(0);
    TEST_ASSERT_FALSE(fwd->plainFallbackActive());
  }
  TEST_ASSERT_EQUAL(15, sink.results.size());  // all got SERVFAIL at the deadline
  for (int u = 0; u < 3; u++) {
    TEST_ASSERT_NOT_EQUAL_MESSAGE(static_cast<int>(HealthState::kDown),
                                  static_cast<int>(fwd->upstreamStatus(u).state), allTransports()[u]->name());
    TEST_ASSERT_TRUE_MESSAGE(fwd->upstreamStatus(u).stats.failed <= 1, allTransports()[u]->name());
  }
}

static void test_deadline_does_not_blame_an_upstream_that_answered_meanwhile() {
  // Same rule as the hedge: an upstream that answered anything since this query was
  // sent is alive, just slow on this name.
  upstream::ITransport* chain[] = {dot1.get(), plain.get()};
  fwd =
      std::make_unique<Forwarder>(upstream::ForwarderConfig{}, chain, 2, fakeClock, fakeRandom, logger, sink);
  dot1->responder = [](const Bytes& q) -> Bytes {
    dns::Query parsed;
    dns::parseQuery(q.data(), q.size(), parsed);
    if (std::string(parsed.qname).find("slow") != std::string::npos) return {};  // never answered
    return FakeTransport::defaultAnswer(q);
  };
  fwd->submit(1, query("slow.example"));
  fwd->poll(0);
  fakeClock.advanceMs(500);
  fwd->submit(2, query("fast.example"));  // answered: the upstream is alive
  fwd->poll(0);
  for (int step = 0; step < 25; step++) {
    fakeClock.advanceMs(100);
    fwd->poll(0);
  }
  TEST_ASSERT_EQUAL(2, sink.results.size());
  TEST_ASSERT_FALSE(sink.results[1].ok);  // the slow one still gets SERVFAIL
  TEST_ASSERT_EQUAL_UINT32(0, fwd->upstreamStatus(0).stats.failed);
}

static void test_encrypted_upstreams_are_retried_often_while_plain_dns_is_used() {
  // With plain fallback working, "every upstream down" never held, so the outage cap
  // didn't apply: encrypted upstreams backed off to 5 min and the LAN stayed on plain
  // DNS that long after they came back. While every encrypted one is down, retry them
  // at least every outageProbeMs.
  const upstream::ForwarderConfig cfg;
  downAll(*dot1);
  downAll(*dot2);
  downAll(*doh);
  for (int i = 0; i < 40; i++) {
    fwd->submit(100 + i, query("plain" + std::to_string(i) + ".example"));
    fwd->poll(0);
    fakeClock.advanceMs(cfg.outageProbeMs + 2000);
  }
  TEST_ASSERT_TRUE(fwd->plainFallbackActive());
  for (int u = 0; u < 3; u++)
    TEST_ASSERT_TRUE_MESSAGE(fwd->upstreamStatus(u).backoffMs <= cfg.outageProbeMs,
                             allTransports()[u]->name());
  dot1->mode = FakeTransport::Mode::kAnswer;
  fakeClock.advanceMs(cfg.outageProbeMs + 2000);
  sink.results.clear();
  fwd->submit(200, query("encrypted-again.example"));
  fwd->poll(0);
  TEST_ASSERT_EQUAL(1, sink.results.size());
  TEST_ASSERT_TRUE(sink.results[0].authenticated);
  TEST_ASSERT_FALSE(fwd->plainFallbackActive());
}

static void test_an_answer_too_big_fails_only_that_query_and_blames_nobody() {
  // Audit 2026-11: an answer over 4 KB (big TXT/DNSKEY sets with DO) was skipped, its
  // query hit the deadline and the healthy upstream was blamed; over DoH the
  // connection was also closed. Now the client gets SERVFAIL at once.
  dot1->responder = [](const Bytes& q) -> Bytes {
    Bytes r = FakeTransport::defaultAnswer(q);
    dns::Query parsed;
    dns::parseQuery(q.data(), q.size(), parsed);
    if (std::string(parsed.qname) == "big.example") r.resize(Forwarder::kMaxAnswer + 100, 0);
    return r;
  };
  fwd->submit(1, query("big.example"));
  fwd->submit(2, query("small.example"));
  fwd->poll(0);
  TEST_ASSERT_EQUAL(2, sink.results.size());
  for (const Result& r : sink.results) TEST_ASSERT_EQUAL(r.token == 2, r.ok);
  TEST_ASSERT_TRUE(sink.lastFailure == upstream::Failure::kTooBig);  // an old answer would be wrong
  TEST_ASSERT_EQUAL_UINT32(0, fwd->upstreamStatus(0).stats.failed);
  TEST_ASSERT_EQUAL(0, dot2->sent.size());  // not rerouted: no upstream would do better
  TEST_ASSERT_TRUE(dot1->connected());
  TEST_ASSERT_EQUAL(0, fwd->inFlight());
}

static void test_plain_udp_gets_a_new_socket_after_each_burst() {
  // Audit 2026-11: plain fallback kept one socket (one source port) while busy, so the
  // 16-bit ID was the only thing an off-path spoofer had to guess.
  downAll(*dot1);
  downAll(*dot2);
  downAll(*doh);
  for (int i = 0; i < 4; i++) {
    fwd->submit(i, query("p" + std::to_string(i) + ".example"));
    fwd->poll(0);
    fwd->poll(0);
  }
  TEST_ASSERT_TRUE(fwd->plainFallbackActive());
  const int connects = plain->connects;
  for (int i = 0; i < 3; i++) {
    fwd->submit(10 + i, query("q" + std::to_string(i) + ".example"));
    fwd->poll(0);  // answered
    fwd->poll(0);  // nothing in flight: closed
    TEST_ASSERT_FALSE(plain->connected());
  }
  TEST_ASSERT_EQUAL(connects + 3, plain->connects);
}

// --- after an internet drop: slow internet, many queries, scarce internal RAM --------

static int tlsConnected() {
  return (dot1->connected() ? 1 : 0) + (dot2->connected() ? 1 : 0) + (doh->connected() ? 1 : 0);
}

static void test_hedges_dont_mark_a_slow_but_answering_upstream_down() {
  // Found on hardware: after a router restart the restored internet was slow, so
  // queries hedged and each hedge counted as a failure of an upstream that was still
  // answering. Every upstream was marked down in turn. A reply of any kind since the
  // query was sent means the upstream is alive: hedge, but don't blame it.
  dot1->holdReplies = true;
  dot2->holdReplies = true;  // the hedge target is slow too: nothing is answered early
  for (int round = 0; round < 4; round++) {
    fwd->submit(10 + round * 2, query("first" + std::to_string(round) + ".example"));
    fwd->poll(0);
    fakeClock.advanceMs(500);
    fwd->submit(11 + round * 2, query("second" + std::to_string(round) + ".example"));
    fwd->poll(0);
    fakeClock.advanceMs(500);
    dot1->inbox.push_back(dot1->held.front());  // only the first query's answer arrives
    dot1->held.pop_front();
    fwd->poll(0);
    fakeClock.advanceMs(1250);  // the second query is due for a hedge
    fwd->poll(0);
    dot1->held.clear();
    dot2->release();
    fwd->poll(0);
    fakeClock.advanceMs(2000);
    fwd->poll(0);
  }
  TEST_ASSERT_EQUAL(4, dot2->sent.size());  // every second query was hedged
  TEST_ASSERT_EQUAL_UINT32(0, fwd->upstreamStatus(0).stats.failed);
  TEST_ASSERT_EQUAL(static_cast<int>(HealthState::kUp), static_cast<int>(fwd->upstreamStatus(0).state));
}

static void test_tls_connections_are_capped_closing_the_idlest() {
  // Found on hardware: with no limit, failover opened a TLS session to upstream after
  // upstream (~45 KB of internal RAM each) until handshakes failed and packets were
  // dropped; only a reboot recovered. At most maxTlsConnections stay open.
  upstream::ForwarderConfig cfg;
  cfg.health.baseBackoffMs = 60000;  // keep both DoT upstreams down for the whole test
  cfg.health.failuresToDown = 1;     // stuck queries count once per upstream: one is enough
  build(cfg);
  dot1->mode = dot2->mode = FakeTransport::Mode::kSilent;  // connected, never answer
  for (int i = 0; i < 3; i++) fwd->submit(20 + i, query("q" + std::to_string(i) + ".example"));
  fwd->poll(0);
  fakeClock.advanceMs(1200);
  fwd->poll(0);  // hedged to dot2: dot1 blamed down
  fakeClock.advanceMs(1300);
  fwd->poll(0);  // deadline: dot2 blamed down; both still connected and now idle
  TEST_ASSERT_EQUAL(2, tlsConnected());
  TEST_ASSERT_EQUAL(static_cast<int>(HealthState::kDown), static_cast<int>(fwd->upstreamStatus(0).state));
  TEST_ASSERT_EQUAL(static_cast<int>(HealthState::kDown), static_cast<int>(fwd->upstreamStatus(1).state));
  sink.results.clear();
  fwd->submit(30, query("third.example"));
  fwd->poll(0);  // goes to DoH: the longest-idle connection (dot1) is closed first
  TEST_ASSERT_EQUAL(1, dot1->closes);
  TEST_ASSERT_EQUAL(0, dot2->closes);
  TEST_ASSERT_EQUAL(2, tlsConnected());
  TEST_ASSERT_EQUAL(1, sink.results.size());
  TEST_ASSERT_TRUE(sink.results[0].ok);
}

static void test_no_new_tls_connection_while_every_open_one_is_busy() {
  upstream::ForwarderConfig cfg;
  cfg.maxTlsConnections = 1;
  build(cfg);
  dot1->holdReplies = true;
  fwd->submit(40, query("slow.example"));
  fwd->poll(0);
  fakeClock.advanceMs(1300);
  fwd->poll(0);  // hedge due, but dot2 would need a second connection: keep waiting
  TEST_ASSERT_EQUAL(0, dot2->connects);
  TEST_ASSERT_EQUAL(1, tlsConnected());
  dot1->release();
  fwd->poll(0);
  TEST_ASSERT_EQUAL(1, sink.results.size());
  TEST_ASSERT_TRUE(sink.results[0].ok);  // the slow answer still reached the client

  // A new query for another upstream waits until the open one is idle, then replaces it.
  dot1->mode = FakeTransport::Mode::kSilent;
  for (int i = 0; i < 3; i++) {  // dot1 times out three times: down, connection left open
    fwd->submit(41 + i, query("s" + std::to_string(i) + ".example"));
    fwd->poll(0);
    fakeClock.advanceMs(2600);
    fwd->poll(0);
  }
  TEST_ASSERT_EQUAL(0, dot2->connects);
  TEST_ASSERT_TRUE(dot1->connected());
  sink.results.clear();
  fwd->submit(50, query("after.example"));
  fwd->poll(0);
  TEST_ASSERT_EQUAL(1, dot2->connects);
  TEST_ASSERT_FALSE(dot1->connected());
  TEST_ASSERT_TRUE(sink.results.size() == 1 && sink.results[0].ok);
}

static void test_tls_stage_connect_errors_are_logged() {
  downAll(*dot1);
  fwd->submit(60, query("tcp.example"));  // TCP-level failure (no TLS error): routine
  fwd->poll(0);
  TEST_ASSERT_EQUAL(0, logger.count(hal::LogLevel::kWarn, "TLS connect failed"));
  dot1->tlsError = -0x7F00;  // MBEDTLS_ERR_SSL_ALLOC_FAILED
  fakeClock.advanceMs(100);
  fwd->submit(61, query("tls.example"));
  fwd->poll(0);
  TEST_ASSERT_EQUAL(1, logger.count(hal::LogLevel::kWarn, "cf-dot: TLS connect failed (error -0x7f00)"));
}

// --- upstream test (dashboard "Test upstreams") ------------------------------------

using upstream::ProbeResult;

static int probeOf(size_t i) {
  return static_cast<int>(fwd->upstreamStatus(i).probe.result);
}
static int stateOf(size_t i) {
  return static_cast<int>(fwd->upstreamStatus(i).state);
}

static void runProbe(uint64_t stepMs = 100) {
  for (int i = 0; i < 400 && fwd->probing(); i++) {
    fwd->poll(0);
    fakeClock.advanceMs(stepMs);
  }
  TEST_ASSERT_FALSE(fwd->probing());
}

static void test_probe_tests_every_upstream_including_plain_with_fallback_off() {
  upstream::ForwarderConfig cfg;
  cfg.allowPlainFallback = false;
  build(cfg);
  TEST_ASSERT_EQUAL(static_cast<int>(ProbeResult::kNone), probeOf(0));
  TEST_ASSERT_TRUE(fwd->startProbe(query("example.com")));
  TEST_ASSERT_TRUE(fwd->probing());
  for (size_t i = 0; i < 4; i++) TEST_ASSERT_EQUAL(static_cast<int>(ProbeResult::kPending), probeOf(i));
  runProbe();
  for (size_t i = 0; i < 4; i++) TEST_ASSERT_EQUAL(static_cast<int>(ProbeResult::kOk), probeOf(i));
  for (FakeTransport* t : {dot1.get(), dot2.get(), doh.get(), plain.get()})
    TEST_ASSERT_EQUAL(1, t->sent.size());
  TEST_ASSERT_TRUE(sink.results.empty());  // probes never reach the client side
  // A test isn't traffic: standbys stay standby, with no OK count or latency.
  for (size_t i = 0; i < 4; i++) {
    TEST_ASSERT_EQUAL(static_cast<int>(HealthState::kUnknown), stateOf(i));
    TEST_ASSERT_EQUAL_UINT32(0, fwd->upstreamStatus(i).stats.ok);
  }
  TEST_ASSERT_FALSE(fwd->plainFallbackActive());
}

static void test_probe_clears_a_stale_down_state() {
  // Found on hardware: after a short outage the standby upstreams showed "down" for
  // days, because nothing uses a standby while the primary works.
  downAll(*dot1);
  downAll(*dot2);
  for (int i = 0; i < 3; i++) {
    fwd->submit(i, query("q" + std::to_string(i) + ".example"));
    fwd->poll(0);
  }
  TEST_ASSERT_EQUAL(static_cast<int>(HealthState::kDown), stateOf(1));
  dot1->mode = FakeTransport::Mode::kAnswer;
  dot2->mode = FakeTransport::Mode::kAnswer;
  TEST_ASSERT_TRUE(fwd->startProbe(query("example.com")));
  runProbe();
  TEST_ASSERT_EQUAL(static_cast<int>(ProbeResult::kOk), probeOf(1));
  // Back to standby, usable again; its failure history is kept.
  TEST_ASSERT_EQUAL(static_cast<int>(HealthState::kUnknown), stateOf(1));
  TEST_ASSERT_EQUAL_UINT32(0, fwd->upstreamStatus(1).stats.ok);
  TEST_ASSERT_TRUE(fwd->upstreamStatus(1).stats.failed > 0);
}

static void test_probe_leaves_the_active_upstream_up_and_its_counters_alone() {
  fwd->submit(1, query("a.example"));
  fwd->poll(0);
  TEST_ASSERT_EQUAL(static_cast<int>(HealthState::kUp), stateOf(0));
  const uint32_t ok = fwd->upstreamStatus(0).stats.ok;
  TEST_ASSERT_TRUE(fwd->startProbe(query("example.com")));
  runProbe();
  TEST_ASSERT_EQUAL(static_cast<int>(HealthState::kUp), stateOf(0));
  TEST_ASSERT_EQUAL_UINT32(ok, fwd->upstreamStatus(0).stats.ok);
  TEST_ASSERT_EQUAL(static_cast<int>(HealthState::kUnknown), stateOf(1));
}

static void test_probe_failures_are_reported_without_changing_health() {
  dot2->mode = FakeTransport::Mode::kRefuseConnect;
  dot2->tlsError = -0x2700;  // certificate verification failed
  doh->mode = FakeTransport::Mode::kSilent;
  plain->mode = FakeTransport::Mode::kFailSend;
  TEST_ASSERT_TRUE(fwd->startProbe(query("example.com")));
  runProbe();
  TEST_ASSERT_EQUAL(static_cast<int>(ProbeResult::kOk), probeOf(0));
  TEST_ASSERT_EQUAL(static_cast<int>(ProbeResult::kConnectFailed), probeOf(1));
  TEST_ASSERT_EQUAL_INT32(-0x2700, fwd->upstreamStatus(1).probe.tlsError);
  TEST_ASSERT_EQUAL(static_cast<int>(ProbeResult::kTimeout), probeOf(2));
  TEST_ASSERT_EQUAL(static_cast<int>(ProbeResult::kSendFailed), probeOf(3));
  for (size_t i = 1; i < 4; i++) {
    TEST_ASSERT_EQUAL(static_cast<int>(HealthState::kUnknown), stateOf(i));
    TEST_ASSERT_EQUAL_UINT32(0, fwd->upstreamStatus(i).stats.failed);
  }
}

static void test_probe_closed_connection_is_reported() {
  dot2->mode = FakeTransport::Mode::kCloseAfterSend;
  TEST_ASSERT_TRUE(fwd->startProbe(query("example.com")));
  runProbe();
  TEST_ASSERT_EQUAL(static_cast<int>(ProbeResult::kClosed), probeOf(1));
  TEST_ASSERT_EQUAL(static_cast<int>(HealthState::kUnknown), stateOf(1));
}

static void test_probe_runs_alongside_client_queries_and_never_takes_their_slot() {
  dot1->holdReplies = true;
  for (uint32_t i = 0; i < Forwarder::kMaxInFlight; i++)
    TEST_ASSERT_TRUE(fwd->submit(i, query("c" + std::to_string(i) + ".example")));
  TEST_ASSERT_TRUE(fwd->startProbe(query("example.com")));
  TEST_ASSERT_FALSE(fwd->startProbe(query("example.com")));  // one run at a time
  fwd->poll(0);
  TEST_ASSERT_TRUE(fwd->probing());
  dot1->release();
  dot1->holdReplies = false;
  runProbe(10);
  TEST_ASSERT_EQUAL(Forwarder::kMaxInFlight, sink.results.size());
  for (const Result& r : sink.results) TEST_ASSERT_TRUE(r.ok);
  for (size_t i = 0; i < 4; i++) TEST_ASSERT_EQUAL(static_cast<int>(ProbeResult::kOk), probeOf(i));
}

static void test_probe_respects_the_tls_connection_limit() {
  TEST_ASSERT_TRUE(fwd->startProbe(query("example.com")));
  for (int i = 0; i < 400 && fwd->probing(); i++) {
    fwd->poll(0);
    TEST_ASSERT_TRUE(tlsConnected() <= 2);
    fakeClock.advanceMs(100);
  }
  TEST_ASSERT_EQUAL(static_cast<int>(ProbeResult::kOk), probeOf(2));
}

static void test_probe_result_names() {
  TEST_ASSERT_EQUAL_STRING("ok", upstream::probeResultName(ProbeResult::kOk));
  TEST_ASSERT_EQUAL_STRING("connect failed", upstream::probeResultName(ProbeResult::kConnectFailed));
  TEST_ASSERT_EQUAL_STRING("timeout", upstream::probeResultName(ProbeResult::kTimeout));
}

// --- TLS ticket renewal (ForwarderConfig::ticketRefreshMarginMs) -----------------
// Found on the board (2026-11-23): Cloudflare's tickets live 300 s from the full
// handshake (resuming doesn't extend them). A cache-heavy board reconnected only when
// google.com expired (TTL 300) and then paid a full ~1.5 s handshake in the query.

static void withTickets(FakeTransport& t) {
  t.ticketLifetime = 300000;
  t.ticketClock = &fakeClock;
}

// One answered query, then idle until the connection has closed again.
static void answerOnce(uint32_t token, const char* name) {
  fwd->submit(token, query(name));
  fwd->poll(0);
  fakeClock.advanceMs(10000);  // past idleCloseMs
  fwd->poll(0);
  TEST_ASSERT_FALSE(dot1->connected());
}

static void test_without_renewal_a_reconnect_after_300s_is_a_full_handshake() {
  // The bug, reproduced: no renewal, the miss 5 min later pays a full handshake.
  upstream::ForwarderConfig cfg;
  cfg.ticketRefreshMarginMs = 0;
  build(cfg);
  withTickets(*dot1);
  answerOnce(1, "google.com");
  fakeClock.advanceMs(290000);
  answerOnce(2, "google.com");
  TEST_ASSERT_EQUAL(2, dot1->fullHandshakes);
  TEST_ASSERT_EQUAL(0, dot1->resumedHandshakes);
}

static void test_ticket_renewed_with_a_full_handshake_before_it_expires() {
  withTickets(*dot1);
  answerOnce(1, "a.example");  // full handshake at t0 (fakeClock starts at 1000 ms)
  TEST_ASSERT_EQUAL(1, dot1->fullHandshakes);
  fakeClock.advanceMs(240000 - 10000 - 1);  // 1 ms before 60 s are left
  fwd->poll(0);
  TEST_ASSERT_EQUAL(1, dot1->connects);
  fakeClock.advanceMs(1);
  fwd->poll(0);
  TEST_ASSERT_EQUAL(2, dot1->connects);
  TEST_ASSERT_EQUAL(1, dot1->forgets);  // dropped the old ticket first
  TEST_ASSERT_EQUAL(2, dot1->fullHandshakes);
  TEST_ASSERT_EQUAL_UINT32(1, fwd->ticketRefreshes());
  TEST_ASSERT_EQUAL(0, dot2->connects);     // only the preferred upstream
  TEST_ASSERT_EQUAL(1, dot1->sent.size());  // the renewal sends no query
  fakeClock.advanceMs(9000);
  fwd->poll(0);
  TEST_ASSERT_FALSE(dot1->connected());  // idle-closes like any connection
  // A client's miss 4 min later resumes (fast) instead of a full handshake.
  fakeClock.advanceMs(200000);
  fwd->submit(2, query("google.com"));
  fwd->poll(0);
  TEST_ASSERT_EQUAL(2, dot1->fullHandshakes);
  TEST_ASSERT_EQUAL(1, dot1->resumedHandshakes);
  TEST_ASSERT_EQUAL(2, sink.results.size());
}

static void test_ticket_not_renewed_for_an_idle_lan() {
  withTickets(*dot1);
  answerOnce(1, "a.example");
  for (int i = 0; i < 30; i++) {  // the first 30 min after the last query: renewals
    fakeClock.advanceMs(60000);
    fwd->poll(0);
  }
  const int renewals = static_cast<int>(fwd->ticketRefreshes());
  TEST_ASSERT_TRUE(renewals >= 6 && renewals <= 8);  // one per 240 s
  for (int i = 0; i < 60; i++) {                     // then none
    fakeClock.advanceMs(60000);
    fwd->poll(0);
  }
  TEST_ASSERT_EQUAL(renewals, static_cast<int>(fwd->ticketRefreshes()));
}

static void test_ticket_renewal_never_runs_with_queries_in_flight_or_when_off() {
  withTickets(*dot1);
  answerOnce(1, "a.example");
  dot1->mode = FakeTransport::Mode::kSilent;
  fakeClock.advanceMs(250000);
  fwd->submit(2, query("b.example"));  // connects for the query itself (resumed)
  const int afterQuery = dot1->connects;
  fwd->poll(0);
  TEST_ASSERT_EQUAL(afterQuery, dot1->connects);
  TEST_ASSERT_EQUAL_UINT32(0, fwd->ticketRefreshes());
  TEST_ASSERT_EQUAL(0, dot1->forgets);

  dot1->close();
  upstream::ForwarderConfig cfg;
  cfg.ticketRefreshMarginMs = 0;
  build(cfg);
  dot1->mode = FakeTransport::Mode::kAnswer;
  dot1->connects = 0;
  answerOnce(3, "c.example");
  fakeClock.advanceMs(600000);
  fwd->poll(0);
  TEST_ASSERT_EQUAL(1, dot1->connects);
}

static void test_no_renewal_without_a_ticket() {
  // Transports that report no ticket (plain UDP, or a server that sends none).
  answerOnce(1, "a.example");
  fakeClock.advanceMs(600000);
  fwd->poll(0);
  TEST_ASSERT_EQUAL(1, dot1->connects);
  TEST_ASSERT_EQUAL(0, dot1->forgets);
}

static void test_failed_ticket_renewal_blames_nobody_and_waits() {
  withTickets(*dot1);
  answerOnce(1, "a.example");
  dot1->mode = FakeTransport::Mode::kRefuseConnect;
  fakeClock.advanceMs(230000);
  fwd->poll(0);
  TEST_ASSERT_EQUAL(2, dot1->connects);
  TEST_ASSERT_EQUAL_UINT32(0, fwd->ticketRefreshes());
  // Still Up from its last answer: a failed renewal counts against nothing.
  TEST_ASSERT_EQUAL(static_cast<int>(HealthState::kUp), static_cast<int>(fwd->upstreamStatus(0).state));
  TEST_ASSERT_EQUAL_UINT32(0, fwd->upstreamStatus(0).stats.failed);
  fakeClock.advanceMs(1000);
  fwd->poll(0);  // no retry on every poll
  TEST_ASSERT_EQUAL(2, dot1->connects);
}

static void test_ticket_renewal_never_evicts_an_open_connection() {
  upstream::ForwarderConfig cfg;
  cfg.maxTlsConnections = 1;
  cfg.idleCloseMs = 3600000;  // keep dot2's connection open for the whole test
  build(cfg);
  withTickets(*dot1);
  fwd->submit(1, query("a.example"));
  fwd->poll(0);
  dot1->close();
  TEST_ASSERT_TRUE(dot2->connect(1000) == IoStatus::kOk);  // the one TLS slot is taken
  fakeClock.advanceMs(250000);
  fwd->poll(0);
  TEST_ASSERT_TRUE(dot2->connected());
  TEST_ASSERT_FALSE(dot1->connected());
  TEST_ASSERT_EQUAL(1, dot1->connects);
  TEST_ASSERT_EQUAL_UINT32(0, fwd->ticketRefreshes());
}

static void test_ticket_renewal_waits_while_a_query_is_in_flight_elsewhere() {
  // The preferred upstream is idle and due for renewal, but a client's query is in
  // flight on another one: a blocking full handshake now would delay its answer.
  withTickets(*dot1);
  answerOnce(1, "a.example");
  fakeClock.advanceMs(250000);
  dot1->mode = FakeTransport::Mode::kRefuseConnect;  // this query fails over to dot2...
  dot2->mode = FakeTransport::Mode::kSilent;         // ...and stays in flight there
  fwd->submit(2, query("b.example"));
  TEST_ASSERT_TRUE(dot2->connected());
  TEST_ASSERT_FALSE(dot1->connected());
  dot1->mode = FakeTransport::Mode::kAnswer;
  const int before = dot1->connects;
  fwd->poll(0);
  TEST_ASSERT_EQUAL(before, dot1->connects);
  TEST_ASSERT_EQUAL_UINT32(0, fwd->ticketRefreshes());
}

int main(int, char**) {
  UNITY_BEGIN();
  RUN_TEST(test_health_goes_down_after_three_failures_and_backs_off);
  RUN_TEST(test_health_probe_failure_doubles_backoff_and_success_recovers);
  RUN_TEST(test_health_backoff_is_capped);
  RUN_TEST(test_health_failures_while_down_dont_extend_the_backoff);
  RUN_TEST(test_stream_deframer_handles_split_and_coalesced_frames);
  RUN_TEST(test_stream_deframer_skips_oversized_frames);
  RUN_TEST(test_stream_deframer_reports_dropped_frame_ids);
  RUN_TEST(test_http_parser_skips_a_body_too_big_for_the_buffer);
  RUN_TEST(test_http_parser_body_cap_below_the_buffer);
  RUN_TEST(test_stream_deframer_fails_only_when_full_of_untaken_frames);
  RUN_TEST(test_doh_request_head);
  RUN_TEST(test_http_parser_complete_response_byte_by_byte);
  RUN_TEST(test_http_parser_rejects_bad_input);
  RUN_TEST(test_answers_from_primary_dot_with_opt_stripped);
  RUN_TEST(test_falls_through_to_next_upstream_when_connect_fails);
  RUN_TEST(test_down_upstream_is_skipped_until_backoff_then_probed);
  RUN_TEST(test_slow_upstream_is_hedged_and_late_reply_ignored);
  RUN_TEST(test_deadline_gives_servfail);
  RUN_TEST(test_plain_fallback_only_when_all_encrypted_down_and_logged_once);
  RUN_TEST(test_strict_mode_servfails_instead_of_plain);
  RUN_TEST(test_forged_or_mismatched_replies_are_ignored);
  RUN_TEST(test_pipelines_queries_and_matches_out_of_order_replies);
  RUN_TEST(test_doh_sends_one_request_at_a_time);
  RUN_TEST(test_table_full_rejects_submit);
  RUN_TEST(test_closed_connection_reroutes_in_flight_queries);
  RUN_TEST(test_malformed_reply_counts_as_failure_and_reroutes);
  RUN_TEST(test_failed_send_reroutes_other_pipelined_queries);
  RUN_TEST(test_abandoned_doh_request_closes_stream);
  RUN_TEST(test_consecutive_slow_doh_queries_do_not_enable_plain_fallback);
  RUN_TEST(test_silent_doh_is_confirmed_down_and_plain_fallback_recovers);
  RUN_TEST(test_silent_doh_recovery_probe_backs_off);
  RUN_TEST(test_silent_doh_check_respects_strict_mode);
  RUN_TEST(test_doh_health_check_does_not_delay_other_encrypted_resolver);
  RUN_TEST(test_queued_doh_query_can_return_after_alternative_fails);
  RUN_TEST(test_hedge_keeps_waiting_when_doh_health_check_is_running);
  RUN_TEST(test_doh_hard_failures_still_enable_plain_fallback_after_slow_reply);
  RUN_TEST(test_doh_hedges_stay_degraded_without_marking_down);
  RUN_TEST(test_unmatched_udp_reply_is_not_health_evidence);
  RUN_TEST(test_all_replies_after_hedge_still_show_authenticated_upstream_alive);
  RUN_TEST(test_doh_too_big_keeps_connection_for_queued_query);
  RUN_TEST(test_doh_bad_probe_keeps_connection);
  RUN_TEST(test_idle_connections_are_closed_before_the_server_does);
  RUN_TEST(test_reply_flood_cannot_trap_poll);
  RUN_TEST(test_slow_failing_connects_respect_the_blocking_budget);
  RUN_TEST(test_successful_connect_after_deadline_does_not_send_expired_query);
  RUN_TEST(test_a_down_upstream_says_when_it_will_be_tried_again);
  RUN_TEST(test_a_query_that_waited_too_long_is_not_tried);
  RUN_TEST(test_no_connect_for_a_query_older_than_4_s);
  RUN_TEST(test_a_query_that_gets_too_old_while_it_waits_for_a_connect_fails_at_once);
  RUN_TEST(test_an_old_query_takes_the_connection_that_is_open);
  RUN_TEST(test_an_old_query_does_not_leave_its_connection_for_a_new_one);
  RUN_TEST(test_skipping_a_connect_leaves_a_down_upstream_down);
  RUN_TEST(test_a_burst_is_answered_although_the_first_upstream_is_dead);
  RUN_TEST(test_an_old_query_still_goes_to_plain_dns);
  RUN_TEST(test_a_query_that_waited_has_the_rest_of_its_time);
  RUN_TEST(test_a_query_that_did_not_wait_has_the_whole_deadline);
  RUN_TEST(test_queued_queries_fail_in_time_while_no_upstream_can_be_reached);
  RUN_TEST(test_queries_behind_a_slow_handshake_are_still_answered);
  RUN_TEST(test_deadline_does_not_blame_an_upstream_that_had_no_time_to_answer);
  RUN_TEST(test_deadline_blames_an_upstream_that_had_time_to_answer);
  RUN_TEST(test_failed_doh_does_not_reconnect_for_each_queued_query);
  RUN_TEST(test_outage_keeps_probing_often_so_recovery_is_fast);
  RUN_TEST(test_unreachable_when_every_usable_upstream_is_down);
  RUN_TEST(test_what_counts_as_an_outage);
  RUN_TEST(test_silence_is_an_outage_only_with_a_check);
  RUN_TEST(test_a_check_of_our_own_tells_a_dead_name_from_an_outage);
  RUN_TEST(test_checks_during_an_outage_only_while_somebody_asks);
  RUN_TEST(test_recovery_after_outage_resets_the_others_to_unknown);
  RUN_TEST(test_one_dead_provider_still_backs_off_normally);
  RUN_TEST(test_plain_upstream_state_isnt_left_stale_after_encrypted_returns);
  RUN_TEST(test_a_burst_of_stuck_queries_counts_as_one_failure);
  RUN_TEST(test_deadline_does_not_blame_an_upstream_that_answered_meanwhile);
  RUN_TEST(test_encrypted_upstreams_are_retried_often_while_plain_dns_is_used);
  RUN_TEST(test_an_answer_too_big_fails_only_that_query_and_blames_nobody);
  RUN_TEST(test_plain_udp_gets_a_new_socket_after_each_burst);
  RUN_TEST(test_hedges_dont_mark_a_slow_but_answering_upstream_down);
  RUN_TEST(test_tls_connections_are_capped_closing_the_idlest);
  RUN_TEST(test_no_new_tls_connection_while_every_open_one_is_busy);
  RUN_TEST(test_tls_stage_connect_errors_are_logged);
  RUN_TEST(test_probe_tests_every_upstream_including_plain_with_fallback_off);
  RUN_TEST(test_probe_clears_a_stale_down_state);
  RUN_TEST(test_probe_leaves_the_active_upstream_up_and_its_counters_alone);
  RUN_TEST(test_probe_failures_are_reported_without_changing_health);
  RUN_TEST(test_probe_closed_connection_is_reported);
  RUN_TEST(test_probe_runs_alongside_client_queries_and_never_takes_their_slot);
  RUN_TEST(test_probe_respects_the_tls_connection_limit);
  RUN_TEST(test_probe_result_names);
  RUN_TEST(test_without_renewal_a_reconnect_after_300s_is_a_full_handshake);
  RUN_TEST(test_ticket_renewed_with_a_full_handshake_before_it_expires);
  RUN_TEST(test_ticket_not_renewed_for_an_idle_lan);
  RUN_TEST(test_ticket_renewal_never_runs_with_queries_in_flight_or_when_off);
  RUN_TEST(test_no_renewal_without_a_ticket);
  RUN_TEST(test_failed_ticket_renewal_blames_nobody_and_waits);
  RUN_TEST(test_ticket_renewal_never_evicts_an_open_connection);
  RUN_TEST(test_a_slow_cpu_gets_more_time);
  RUN_TEST(test_ticket_renewal_waits_while_a_query_is_in_flight_elsewhere);
  return UNITY_END();
}
