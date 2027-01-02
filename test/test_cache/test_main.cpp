// Tests for lib/core/cache: TTL aging and expiry, LRU eviction (by entry count and by
// payload memory), negative caching, what is never cached, and key separation.

#include <unity.h>

#include <algorithm>
#include <memory>
#include <string>
#include <vector>

#include "cache/response_cache.h"
#include "dns/rewrite_reply.h"
#include "fakes/dns_builder.h"
#include "fakes/fake_clock.h"

using namespace testdns;

static FakeClock fakeClock;
static std::vector<uint64_t> memory;  // uint64 storage keeps the region 8-byte aligned
static std::unique_ptr<cache::ResponseCache> c;
static uint8_t out[8192];

static void makeCache(const cache::CacheConfig& cfg) {
  memory.assign(cache::ResponseCache::requiredBytes(cfg) / 8 + 1, 0);
  c = std::make_unique<cache::ResponseCache>(cfg, memory.data(), fakeClock);
}

void setUp() {
  fakeClock = FakeClock{};
  cache::CacheConfig cfg;
  cfg.maxEntries = 8;
  cfg.arenaBytes = 64 * 1024;
  makeCache(cfg);
}
void tearDown() {
  c.reset();
}

static dns::Query query(const std::string& name, uint16_t type = dns::kTypeA, bool dnssecOk = false) {
  QueryOpts o;
  o.edns = dnssecOk;
  o.dnssecOk = dnssecOk;
  Bytes pkt = makeQuery(name, type, o);
  dns::Query q;
  dns::parseQuery(pkt.data(), pkt.size(), q);
  return q;
}

static bool put(const dns::Query& q, Bytes resp, const cache::ResponseCache::KeyHash* key = nullptr) {
  dns::ResponseInfo info;
  TEST_ASSERT_TRUE(dns::inspectResponse(resp.data(), resp.size(), info));
  return c->insert(q, resp.data(), resp.size(), info, key);
}

static Bytes answerA(const std::string& name, uint32_t ttl) {
  return ResponseBuilder(1, name, dns::kTypeA).answerA(ttl, 1, 2, 3, 4).build();
}

static uint32_t firstAnswerTtl(size_t qnameWireLen) {
  return get32(out, 12 + qnameWireLen + 4 + 6);
}

static void test_hit_returns_answer_with_aged_ttl() {
  dns::Query q = query("example.com");
  TEST_ASSERT_TRUE(put(q, answerA("example.com", 300)));
  size_t n = c->lookup(q, out, sizeof(out));
  TEST_ASSERT_TRUE(n > 0);
  TEST_ASSERT_EQUAL_UINT32(300, firstAnswerTtl(q.qnameWireLen));
  fakeClock.advanceSeconds(120);
  n = c->lookup(q, out, sizeof(out));
  TEST_ASSERT_TRUE(n > 0);
  TEST_ASSERT_EQUAL_UINT32(180, firstAnswerTtl(q.qnameWireLen));
  TEST_ASSERT_EQUAL(2, c->stats().hits);
}

// GET /api/why looks without a trace.
static void test_a_look_changes_nothing() {
  const dns::Query q = query("example.com"), old = query("old.example");
  TEST_ASSERT_EQUAL(0, c->peek(q, out, sizeof(out)));
  TEST_ASSERT_TRUE(put(old, answerA("old.example", 300)));
  for (int i = 0; i < 7; i++)
    TEST_ASSERT_TRUE(
        put(query("n" + std::to_string(i) + ".example"), answerA("n" + std::to_string(i) + ".example", 300)));
  fakeClock.advanceSeconds(120);
  const size_t n = c->peek(old, out, sizeof(out));
  TEST_ASSERT_EQUAL(answerA("old.example", 300).size(), n);
  TEST_ASSERT_EQUAL_UINT32(180, firstAnswerTtl(old.qnameWireLen));
  TEST_ASSERT_EQUAL(0, c->peek(old, out, n - 1));
  TEST_ASSERT_EQUAL(0, c->stats().hits + c->stats().misses);
  TEST_ASSERT_TRUE(put(q, answerA("example.com", 300)));  // full: the oldest goes, looked at or not
  TEST_ASSERT_EQUAL(0, c->peek(old, out, sizeof(out)));
  fakeClock.advanceSeconds(300);
  TEST_ASSERT_EQUAL(0, c->peek(q, out, sizeof(out)));
}

static void test_entry_expires_exactly_at_ttl() {
  dns::Query q = query("example.com");
  put(q, answerA("example.com", 60));
  fakeClock.advanceMs(59999);
  TEST_ASSERT_TRUE(c->lookup(q, out, sizeof(out)) > 0);
  fakeClock.advanceMs(1);
  TEST_ASSERT_EQUAL(0, c->lookup(q, out, sizeof(out)));
}

static void test_ttl_is_clamped_to_configured_bounds() {
  cache::CacheConfig cfg;
  cfg.maxEntries = 4;
  cfg.arenaBytes = 4096;
  cfg.minTtl = 30;
  cfg.maxTtl = 3600;
  makeCache(cfg);
  dns::Query q = query("short.example");
  put(q, answerA("short.example", 5));
  fakeClock.advanceSeconds(20);
  TEST_ASSERT_TRUE(c->lookup(q, out, sizeof(out)) > 0);  // kept for minTtl, served TTL 0
  TEST_ASSERT_EQUAL_UINT32(0, firstAnswerTtl(q.qnameWireLen));
  dns::Query lq = query("long.example");
  put(lq, answerA("long.example", 999999));
  fakeClock.advanceSeconds(3600);
  TEST_ASSERT_EQUAL(0, c->lookup(lq, out, sizeof(out)));
}

static void test_lru_evicts_least_recently_used_entry() {
  cache::CacheConfig cfg;
  cfg.maxEntries = 2;
  cfg.arenaBytes = 4096;
  makeCache(cfg);
  dns::Query a = query("a.example"), b = query("b.example"), d = query("d.example");
  put(a, answerA("a.example", 300));
  put(b, answerA("b.example", 300));
  TEST_ASSERT_TRUE(c->lookup(a, out, sizeof(out)) > 0);  // a becomes most recent
  put(d, answerA("d.example", 300));                     // evicts b
  TEST_ASSERT_TRUE(c->lookup(a, out, sizeof(out)) > 0);
  TEST_ASSERT_EQUAL(0, c->lookup(b, out, sizeof(out)));
  TEST_ASSERT_TRUE(c->lookup(d, out, sizeof(out)) > 0);
  TEST_ASSERT_EQUAL(1, c->stats().evictions);
}

static void test_payload_memory_pressure_evicts_until_it_fits() {
  cache::CacheConfig cfg;
  cfg.maxEntries = 64;
  cfg.arenaBytes = 8 * cache::ResponseCache::kBlockSize;  // 1 KB of payload
  makeCache(cfg);
  dns::Query t1 = query("t1.example", dns::kTypeTxt), t2 = query("t2.example", dns::kTypeTxt);
  TEST_ASSERT_TRUE(put(t1, ResponseBuilder(1, "t1.example", dns::kTypeTxt).answerTxt(300, 500).build()));
  TEST_ASSERT_TRUE(put(t2, ResponseBuilder(1, "t2.example", dns::kTypeTxt).answerTxt(300, 500).build()));
  TEST_ASSERT_EQUAL(0, c->lookup(t1, out, sizeof(out)));  // t1 evicted to make room
  TEST_ASSERT_TRUE(c->lookup(t2, out, sizeof(out)) > 0);
  // An answer bigger than the whole arena is refused instead of flushing everything.
  dns::Query huge = query("huge.example", dns::kTypeTxt);
  TEST_ASSERT_FALSE(
      put(huge, ResponseBuilder(1, "huge.example", dns::kTypeTxt).answerTxt(300, 2000).build()));
  TEST_ASSERT_TRUE(c->lookup(t2, out, sizeof(out)) > 0);
}

static void test_payload_spanning_blocks_round_trips_exactly() {
  dns::Query q = query("multi.example", dns::kTypeTxt);
  Bytes resp = ResponseBuilder(1, "multi.example", dns::kTypeTxt).answerTxt(300, 700).build();
  put(q, resp);
  size_t n = c->lookup(q, out, sizeof(out));
  TEST_ASSERT_EQUAL(resp.size(), n);
  TEST_ASSERT_EQUAL_HEX8_ARRAY(resp.data(), out, n);
}

static void test_negative_answers_use_soa_and_caps() {
  dns::Query nx = query("nx.example");
  put(nx, ResponseBuilder(1, "nx.example", dns::kTypeA, 0x8183).authoritySoa(3600, 600).build());
  fakeClock.advanceSeconds(599);
  TEST_ASSERT_TRUE(c->lookup(nx, out, sizeof(out)) > 0);
  fakeClock.advanceSeconds(1);
  TEST_ASSERT_EQUAL(0, c->lookup(nx, out, sizeof(out)));

  dns::Query nodata = query("v4only.example", dns::kTypeAaaa);
  put(nodata, ResponseBuilder(1, "v4only.example", dns::kTypeAaaa).build());  // no SOA
  fakeClock.advanceSeconds(29);
  TEST_ASSERT_TRUE(c->lookup(nodata, out, sizeof(out)) > 0);
  fakeClock.advanceSeconds(1);
  TEST_ASSERT_EQUAL(0, c->lookup(nodata, out, sizeof(out)));

  dns::Query capped = query("capped.example");
  put(capped, ResponseBuilder(1, "capped.example", dns::kTypeA, 0x8183).authoritySoa(86400, 86400).build());
  fakeClock.advanceSeconds(10800);
  TEST_ASSERT_EQUAL(0, c->lookup(capped, out, sizeof(out)));
}

static void test_never_caches_servfail_truncated_or_zero_ttl() {
  dns::Query q = query("bad.example");
  TEST_ASSERT_FALSE(put(q, ResponseBuilder(1, "bad.example", dns::kTypeA, 0x8182).build()));
  TEST_ASSERT_FALSE(put(q, ResponseBuilder(1, "bad.example", dns::kTypeA, 0x8185).build()));
  TEST_ASSERT_FALSE(
      put(q, ResponseBuilder(1, "bad.example", dns::kTypeA, 0x8380).answerA(60, 1, 1, 1, 1).build()));
  TEST_ASSERT_FALSE(put(q, answerA("bad.example", 0)));
  TEST_ASSERT_EQUAL(0, c->stats().entries);
}

static void test_refuses_answers_still_carrying_opt() {
  dns::Query q = query("opt.example");
  Bytes r = ResponseBuilder(1, "opt.example", dns::kTypeA).answerA(60, 1, 1, 1, 1).opt().build();
  TEST_ASSERT_FALSE(put(q, r));
}

static void test_refuses_answer_for_a_different_question() {
  // An answer for evil.example must never be filed under a query for bank.example.
  dns::Query bank = query("bank.example");
  TEST_ASSERT_FALSE(put(bank, answerA("evil.example", 300)));
  TEST_ASSERT_FALSE(put(bank, ResponseBuilder(1, "bank.example", dns::kTypeAaaa).build()));
  TEST_ASSERT_EQUAL(0, c->stats().entries);
  TEST_ASSERT_EQUAL(0, c->lookup(bank, out, sizeof(out)));
}

static void test_keys_separate_type_and_do_bit_but_ignore_case() {
  dns::Query a = query("Example.COM");
  put(a, answerA("example.com", 300));
  TEST_ASSERT_TRUE(c->lookup(query("example.com"), out, sizeof(out)) > 0);
  TEST_ASSERT_EQUAL(0, c->lookup(query("example.com", dns::kTypeAaaa), out, sizeof(out)));
  TEST_ASSERT_EQUAL(0, c->lookup(query("example.com", dns::kTypeA, true), out, sizeof(out)));
}

static void test_question_at_payload_block_boundaries() {
  // 110 text bytes + two wire bytes + header + type/class = exactly 128 bytes.
  for (size_t len : {size_t{109}, size_t{110}, size_t{111}, size_t{253}}) {
    std::string name;
    size_t left = len;
    while (left > 63) {
      name += std::string(63, 'a') + ".";
      left -= 64;
    }
    name += std::string(left, 'b');
    std::string upper = name;
    for (char& ch : upper)
      if (ch >= 'a' && ch <= 'z') ch -= 'a' - 'A';
    const dns::Query q = query(name);
    TEST_ASSERT_EQUAL_UINT32(len, q.qnameLen);
    TEST_ASSERT_TRUE(put(q, answerA(upper, 300)));
    const size_t n = c->lookup(q, out, sizeof(out));
    TEST_ASSERT_TRUE(n > 0);
    TEST_ASSERT_EQUAL_UINT32(300, firstAnswerTtl(q.qnameWireLen));
    TEST_ASSERT_EQUAL(0, c->lookup(query(name, dns::kTypeAaaa), out, sizeof(out)));
  }
}

static void test_compressed_question_in_later_payload_block() {
  // The question points to the second answer's owner. Its name lies beyond the
  // first block, so the first-block check must fall back to the spanning path.
  const dns::Query q = query("compressed.example");
  Bytes r;
  put16(r, 1);
  put16(r, 0x8180);
  put16(r, 1);
  put16(r, 2);
  put16(r, 0);
  put16(r, 0);
  put16(r, 0xc000);
  put16(r, dns::kTypeA);
  put16(r, dns::kClassIn);
  r.push_back(0);
  put16(r, dns::kTypeTxt);
  put16(r, dns::kClassIn);
  put32(r, 300);
  put16(r, 121);
  r.push_back(120);
  r.insert(r.end(), 120, 'x');
  const size_t owner = r.size();
  TEST_ASSERT_TRUE(owner >= cache::ResponseCache::kBlockSize);
  r[12] = static_cast<uint8_t>(0xc0 | (owner >> 8));
  r[13] = static_cast<uint8_t>(owner);
  putName(r, "compressed.example");
  put16(r, dns::kTypeA);
  put16(r, dns::kClassIn);
  put32(r, 300);
  put16(r, 4);
  r.insert(r.end(), {1, 2, 3, 4});
  TEST_ASSERT_TRUE(put(q, r));
  TEST_ASSERT_EQUAL_UINT32(r.size(), c->lookup(q, out, sizeof(out)));
  TEST_ASSERT_EQUAL_HEX8_ARRAY(r.data(), out, r.size());
  fakeClock.advanceSeconds(20);
  TEST_ASSERT_EQUAL_UINT32(r.size(), c->lookup(q, out, sizeof(out)));
}

static void test_repeated_hits_keep_lru_order() {
  cache::CacheConfig cfg;
  cfg.maxEntries = 2;
  cfg.arenaBytes = 4096;
  makeCache(cfg);
  const dns::Query a = query("a.example"), b = query("b.example"), d = query("d.example");
  TEST_ASSERT_TRUE(put(a, answerA("a.example", 60)));
  TEST_ASSERT_TRUE(put(b, answerA("b.example", 60)));
  for (int i = 0; i < 10; i++) TEST_ASSERT_TRUE(c->lookup(a, out, sizeof(out)) > 0);
  TEST_ASSERT_TRUE(put(d, answerA("d.example", 60)));
  TEST_ASSERT_EQUAL(0, c->lookup(b, out, sizeof(out)));
  TEST_ASSERT_TRUE(c->lookup(a, out, sizeof(out)) > 0);
  TEST_ASSERT_TRUE(c->lookup(d, out, sizeof(out)) > 0);
}

static void test_reuse_hash_for_interleaved_misses_and_expired_entries() {
  dns::Query a = query("a.example"), b = query("b.example", dns::kTypeA, true);
  cache::ResponseCache::KeyHash aKey, bKey;
  TEST_ASSERT_EQUAL(0, c->lookup(a, out, sizeof(out), &aKey));
  TEST_ASSERT_EQUAL(0, c->lookup(b, out, sizeof(out), &bKey));
  // Complete out of order, as the upstream task can.
  TEST_ASSERT_TRUE(put(b, answerA("b.example", 10), &bKey));
  TEST_ASSERT_TRUE(put(a, answerA("a.example", 20), &aKey));
  TEST_ASSERT_TRUE(c->lookup(a, out, sizeof(out)) > 0);
  TEST_ASSERT_TRUE(c->lookup(b, out, sizeof(out)) > 0);
  TEST_ASSERT_EQUAL(0, c->lookup(query("b.example"), out, sizeof(out)));
  fakeClock.advanceSeconds(20);
  TEST_ASSERT_EQUAL(0, c->lookup(a, out, sizeof(out), &aKey));
  TEST_ASSERT_TRUE(put(a, answerA("a.example", 30), &aKey));
  TEST_ASSERT_TRUE(c->lookup(a, out, sizeof(out)) > 0);
  TEST_ASSERT_EQUAL_UINT32(30, firstAnswerTtl(a.qnameWireLen));
}

static void test_reused_hash_keeps_exact_question_validation() {
  // These names collide under the cache's FNV-1a key (type A, IN, DO=0).
  const char* aName = "6fb819a24b26.example";
  const char* bName = "df7f844e370e.example";
  const dns::Query a = query(aName), b = query(bName);
  cache::ResponseCache::KeyHash aKey, bKey;
  TEST_ASSERT_EQUAL(0, c->lookup(a, out, sizeof(out), &aKey));
  TEST_ASSERT_EQUAL(0, c->lookup(b, out, sizeof(out), &bKey));
  TEST_ASSERT_FALSE(put(a, answerA(bName, 300), &aKey));
  TEST_ASSERT_TRUE(put(a, answerA(aName, 100), &aKey));
  TEST_ASSERT_EQUAL(0, c->lookup(b, out, sizeof(out)));
  TEST_ASSERT_TRUE(put(b, answerA(bName, 200), &bKey));
  TEST_ASSERT_EQUAL_UINT32(2, c->stats().entries);
  TEST_ASSERT_TRUE(c->lookup(a, out, sizeof(out)) > 0);
  TEST_ASSERT_EQUAL_UINT32(100, firstAnswerTtl(a.qnameWireLen));
  TEST_ASSERT_TRUE(c->lookup(b, out, sizeof(out)) > 0);
  TEST_ASSERT_EQUAL_UINT32(200, firstAnswerTtl(b.qnameWireLen));
}

static void test_rewrite_target_reuses_its_own_hash() {
  const dns::Query client = query("alias.example");
  const dns::Query real = query("target.example");
  dns::RewriteAnswer rewrite;
  rewrite.end = dns::RewriteAnswer::End::kForward;
  TEST_ASSERT_TRUE(rewrite.addHop(real.qnameWire, real.qnameWireLen));
  dns::Query target;
  TEST_ASSERT_TRUE(dns::rewriteTargetQuery(client, rewrite, target));
  cache::ResponseCache::KeyHash key;
  TEST_ASSERT_EQUAL(0, c->lookup(target, out, sizeof(out), &key));
  TEST_ASSERT_TRUE(put(target, answerA("target.example", 300), &key));
  TEST_ASSERT_EQUAL(0, c->lookup(client, out, sizeof(out)));
  TEST_ASSERT_TRUE(c->lookup(real, out, sizeof(out)) > 0);
}

static void test_invalid_hash_falls_back_to_recomputing() {
  dns::Query a = query("a.example"), b = query("b.example");
  cache::ResponseCache::KeyHash key;
  TEST_ASSERT_TRUE(put(a, answerA("a.example", 30), &key));
  TEST_ASSERT_TRUE(c->lookup(a, out, sizeof(out), &key) > 0);
  dns::Query invalid;
  TEST_ASSERT_EQUAL(0, c->lookup(invalid, out, sizeof(out), &key));
  TEST_ASSERT_TRUE(put(b, answerA("b.example", 30), &key));
  TEST_ASSERT_TRUE(c->lookup(b, out, sizeof(out)) > 0);
}

static void test_reinsert_replaces_existing_entry() {
  dns::Query q = query("example.com");
  put(q, answerA("example.com", 300));
  put(q, answerA("example.com", 50));
  TEST_ASSERT_EQUAL(1, c->stats().entries);
  c->lookup(q, out, sizeof(out));
  TEST_ASSERT_EQUAL_UINT32(50, firstAnswerTtl(q.qnameWireLen));
}

static void test_clear_empties_and_restores_memory() {
  const uint32_t freeBefore = c->stats().freeBlocks;
  put(query("a.example"), answerA("a.example", 300));
  put(query("b.example"), answerA("b.example", 300));
  c->clear();
  TEST_ASSERT_EQUAL(0, c->stats().entries);
  TEST_ASSERT_EQUAL(freeBefore, c->stats().freeBlocks);
  TEST_ASSERT_EQUAL(0, c->lookup(query("a.example"), out, sizeof(out)));
}

static void test_many_inserts_keep_accounting_consistent() {
  for (int i = 0; i < 500; i++) {
    std::string name = "n" + std::to_string(i) + ".example";
    put(query(name), answerA(name, 300 + i));
    if (i % 7 == 0) fakeClock.advanceSeconds(1);
  }
  const auto st = c->stats();
  TEST_ASSERT_EQUAL(8, st.entries);
  TEST_ASSERT_EQUAL(492, st.evictions);
  TEST_ASSERT_TRUE(c->lookup(query("n499.example"), out, sizeof(out)) > 0);
}

static void test_checking_disabled_answers_are_not_cached() {
  // Audit 2026-11: CD=1 tells the upstream not to validate DNSSEC, so its answer may be
  // bogus data a validating upstream would have refused. The key ignored CD, so one
  // `dig +cd dnssec-failed.org` served that answer to every client for its TTL.
  QueryOpts o;
  o.flags = 0x0110;  // RD + CD
  Bytes pkt = makeQuery("dnssec-failed.org", dns::kTypeA, o);
  dns::Query cdQuery;
  TEST_ASSERT_EQUAL(static_cast<int>(dns::ParseStatus::kOk),
                    static_cast<int>(dns::parseQuery(pkt.data(), pkt.size(), cdQuery)));
  TEST_ASSERT_TRUE(cdQuery.cd());
  TEST_ASSERT_FALSE(put(cdQuery, answerA("dnssec-failed.org", 300)));
  TEST_ASSERT_EQUAL(0, c->lookup(query("dnssec-failed.org"), out, sizeof(out)));
  // A validated answer (CD=0) is cached, and may serve a CD=1 client too.
  TEST_ASSERT_TRUE(put(query("ok.example"), answerA("ok.example", 300)));
  pkt = makeQuery("ok.example", dns::kTypeA, o);
  dns::parseQuery(pkt.data(), pkt.size(), cdQuery);
  TEST_ASSERT_TRUE(c->lookup(cdQuery, out, sizeof(out)) > 0);
}

static void test_compact_pool_size_and_index_limits() {
  const cache::CacheConfig defaults;
  TEST_ASSERT_EQUAL_UINT32(2719744, cache::ResponseCache::requiredBytes(defaults));
  cache::CacheConfig cfg;
  cfg.maxEntries = 65535;
  cfg.arenaBytes = 65535 * cache::ResponseCache::kBlockSize;
  makeCache(cfg);
  TEST_ASSERT_EQUAL_UINT32(65535, c->stats().freeBlocks);
  // Fill the pool all the way to its final representable index.
  for (uint32_t i = 0; i < cfg.maxEntries; i++) {
    std::string name = "n" + std::to_string(i) + ".example";
    TEST_ASSERT_TRUE(put(query(name), answerA(name, 300)));
  }
  TEST_ASSERT_EQUAL_UINT32(65535, c->stats().entries);
  TEST_ASSERT_EQUAL_UINT32(0, c->stats().freeBlocks);
  TEST_ASSERT_TRUE(c->lookup(query("n65534.example"), out, sizeof(out)) > 0);
  TEST_ASSERT_TRUE(put(query("extra.example"), answerA("extra.example", 300)));
  TEST_ASSERT_EQUAL_UINT32(1, c->stats().evictions);
  TEST_ASSERT_EQUAL_UINT32(0, c->lookup(query("n0.example"), out, sizeof(out)));
  c->clear();
  TEST_ASSERT_EQUAL_UINT32(65535, c->stats().freeBlocks);
}

static void test_unrepresentable_cache_is_disabled() {
  cache::CacheConfig cfg;
  cfg.maxEntries = 65536;
  TEST_ASSERT_EQUAL_UINT32(0, cache::ResponseCache::requiredBytes(cfg));
  makeCache(cfg);
  TEST_ASSERT_FALSE(put(query("example.com"), answerA("example.com", 300)));
  TEST_ASSERT_EQUAL_UINT32(0, c->lookup(query("example.com"), out, sizeof(out)));
  cfg.maxEntries = 8;
  cfg.arenaBytes = 65536 * cache::ResponseCache::kBlockSize;
  TEST_ASSERT_EQUAL_UINT32(0, cache::ResponseCache::requiredBytes(cfg));
  makeCache(cfg);
  c->clear();
  TEST_ASSERT_EQUAL_UINT32(0, c->stats().freeBlocks);
}

// --- old answers (RFC 8767) ------------------------------------------------------------

static bool isStale;
static size_t old(const dns::Query& q) {
  return c->lookupStale(q, out, sizeof(out), isStale);
}

static void test_an_expired_answer_stays_for_a_day() {
  const dns::Query q = query("example.com");
  put(q, answerA("example.com", 300));
  fakeClock.advanceSeconds(300);
  TEST_ASSERT_EQUAL(0, c->lookup(q, out, sizeof(out)));  // never a hit
  TEST_ASSERT_EQUAL(0, c->peek(q, out, sizeof(out)));
  TEST_ASSERT_TRUE(old(q) > 0);
  TEST_ASSERT_TRUE(isStale);
  TEST_ASSERT_EQUAL_UINT32(30, firstAnswerTtl(q.qnameWireLen));
  fakeClock.advanceMs(86400 * 1000ull - 1);
  TEST_ASSERT_TRUE(old(q) > 0);
  TEST_ASSERT_EQUAL_UINT32(30, firstAnswerTtl(q.qnameWireLen));
  fakeClock.advanceMs(1);
  TEST_ASSERT_EQUAL(0, old(q));
  TEST_ASSERT_FALSE(isStale);
  TEST_ASSERT_EQUAL(0, old(query("other.example")));
  TEST_ASSERT_EQUAL(0, old(dns::Query{}));
}

static void test_a_fresh_answer_is_not_called_old() {
  const dns::Query q = query("example.com");
  put(q, answerA("example.com", 300));
  fakeClock.advanceSeconds(100);
  const auto before = c->stats();
  TEST_ASSERT_TRUE(old(q) > 0);
  TEST_ASSERT_FALSE(isStale);
  TEST_ASSERT_EQUAL_UINT32(200, firstAnswerTtl(q.qnameWireLen));
  TEST_ASSERT_EQUAL(before.hits, c->stats().hits);
  TEST_ASSERT_EQUAL(before.misses, c->stats().misses);
}

static void test_the_wall_clock_does_not_matter() {
  const dns::Query q = query("example.com");
  put(q, answerA("example.com", 300));
  fakeClock.advanceSeconds(301);
  for (const int64_t unix_ : {0ll, 4102444800ll, 1000ll}) {  // NTP sets it, far ahead and back again
    fakeClock.setUnix(unix_);
    TEST_ASSERT_TRUE(old(q) > 0 && isStale);
  }
}

static void test_old_negative_answers() {
  const dns::Query nx = query("nx.example"), nodata = query("v4only.example", dns::kTypeAaaa);
  put(nx, ResponseBuilder(1, "nx.example", dns::kTypeA, 0x8183).authoritySoa(3600, 600).build());
  put(nodata, ResponseBuilder(1, "v4only.example", dns::kTypeAaaa).authoritySoa(900, 60).build());
  fakeClock.advanceSeconds(700);
  TEST_ASSERT_TRUE(old(nx) > 0 && isStale);
  dns::ResponseInfo info;
  TEST_ASSERT_TRUE(dns::inspectResponse(out, old(nx), info));
  TEST_ASSERT_EQUAL(3, info.rcode);
  TEST_ASSERT_EQUAL_UINT32(30, info.negativeTtl);  // the SOA's too: what clients go by
  TEST_ASSERT_TRUE(old(nodata) > 0 && isStale);
}

static void test_old_answers_with_and_without_dnssec_stay_apart() {
  const dns::Query plain = query("example.com"), signed_ = query("example.com", dns::kTypeA, true);
  put(plain, answerA("example.com", 60));
  fakeClock.advanceSeconds(61);
  TEST_ASSERT_TRUE(old(plain) > 0);
  TEST_ASSERT_EQUAL(0, old(signed_));  // has to know that the signatures are missing
}

static void test_what_holds_now_replaces_an_old_answer_an_error_does_not() {
  const dns::Query q = query("example.com");
  const auto expired = [&] {
    TEST_ASSERT_TRUE(put(q, answerA("example.com", 60)));
    fakeClock.advanceSeconds(61);
    TEST_ASSERT_TRUE(old(q) > 0);
  };
  expired();
  for (const uint16_t flags : {0x8182, 0x8185, 0x8380}) {  // SERVFAIL, REFUSED, truncated
    TEST_ASSERT_FALSE(put(q, ResponseBuilder(1, "example.com", dns::kTypeA, flags).build()));
    TEST_ASSERT_TRUE(old(q) > 0);
  }
  TEST_ASSERT_FALSE(put(q, answerA("other.example", 60)));  // not an answer to this
  TEST_ASSERT_TRUE(old(q) > 0);
  TEST_ASSERT_FALSE(put(q, answerA("example.com", 0)));  // not to be kept, but the old one is wrong now
  TEST_ASSERT_EQUAL(0, old(q));
  expired();
  TEST_ASSERT_FALSE(
      put(q, ResponseBuilder(1, "example.com", dns::kTypeA, 0x8183).authoritySoa(0, 0).build()));
  TEST_ASSERT_EQUAL(0, old(q));
  TEST_ASSERT_EQUAL(0, c->stats().entries);
}

static void test_expired_answers_go_first() {
  cache::CacheConfig cfg;
  cfg.maxEntries = 4;
  cfg.arenaBytes = 8192;
  makeCache(cfg);
  put(query("fresh.example"), answerA("fresh.example", 5000));  // used the longest time ago
  put(query("late.example"), answerA("late.example", 200));
  put(query("early.example"), answerA("early.example", 100));
  put(query("fresh2.example"), answerA("fresh2.example", 6000));
  fakeClock.advanceSeconds(300);
  put(query("n1.example"), answerA("n1.example", 5000));
  TEST_ASSERT_EQUAL(0, old(query("early.example")));  // expired the longest time ago
  TEST_ASSERT_TRUE(old(query("late.example")) > 0);
  put(query("n2.example"), answerA("n2.example", 5000));
  TEST_ASSERT_EQUAL(0, old(query("late.example")));
  TEST_ASSERT_TRUE(c->peek(query("fresh.example"), out, sizeof(out)) > 0);
  put(query("n3.example"), answerA("n3.example", 5000));  // only fresh ones left: the least used
  TEST_ASSERT_EQUAL(0, c->peek(query("fresh.example"), out, sizeof(out)));
  TEST_ASSERT_TRUE(c->peek(query("fresh2.example"), out, sizeof(out)) > 0);
}

// Against a plain model: whatever happens, no fresh answer goes while an expired one is left.
static void test_no_fresh_answer_goes_before_an_expired_one() {
  cache::CacheConfig cfg;
  cfg.maxEntries = 40;
  cfg.arenaBytes = 64 * 1024;
  makeCache(cfg);
  struct Known {
    std::string name;
    uint64_t expires;
  };
  std::vector<Known> model;
  uint32_t seed = 12345;
  const auto rnd = [&](uint32_t n) { return (seed = seed * 1103515245u + 12345u) / 65536u % n; };
  for (int i = 0; i < 4000; i++) {
    fakeClock.advanceSeconds(rnd(20));
    const uint64_t now = fakeClock.monotonicMs();
    const std::string name = "n" + std::to_string(rnd(90)) + ".example";
    const uint32_t ttl = 1 + rnd(900);
    const auto was = std::find_if(model.begin(), model.end(), [&](const Known& k) { return k.name == name; });
    if (was != model.end()) {
      model.erase(was);
    } else if (model.size() == cfg.maxEntries) {
      const auto first = std::min_element(
          model.begin(), model.end(), [](const Known& a, const Known& b) { return a.expires < b.expires; });
      if (first->expires <= now) {
        // Equal times: either may go. Look which.
        const uint64_t t = first->expires;
        TEST_ASSERT_TRUE(put(query(name), answerA(name, ttl)));
        const auto gone = std::find_if(model.begin(), model.end(), [&](const Known& k) {
          return k.expires == t && old(query(k.name)) == 0;
        });
        TEST_ASSERT_TRUE(gone != model.end());
        model.erase(gone);
      } else {
        TEST_ASSERT_TRUE(put(query(name), answerA(name, ttl)));
        const auto gone =
            std::find_if(model.begin(), model.end(), [&](const Known& k) { return old(query(k.name)) == 0; });
        TEST_ASSERT_TRUE(gone != model.end());
        model.erase(gone);
      }
      model.push_back({name, now + ttl * 1000ull});
      continue;
    }
    TEST_ASSERT_TRUE(put(query(name), answerA(name, ttl)));
    model.push_back({name, now + ttl * 1000ull});
    TEST_ASSERT_EQUAL(model.size(), c->stats().entries);
    if (i % 50 == 0)
      for (const Known& k : model) {
        TEST_ASSERT_TRUE(old(query(k.name)) > 0);
        TEST_ASSERT_EQUAL(k.expires <= now, isStale);
      }
  }
}

// A large answer into a cache full of small ones: never more than a few evictions under the lock.
static void test_the_work_for_one_answer_is_limited() {
  constexpr int kMax = cache::ResponseCache::kMaxEvictions;
  cache::CacheConfig cfg;
  cfg.maxEntries = 64;
  cfg.arenaBytes = 64 * cache::ResponseCache::kBlockSize;
  makeCache(cfg);
  for (int i = 0; i < 64; i++)
    TEST_ASSERT_TRUE(
        put(query("n" + std::to_string(i) + ".example"), answerA("n" + std::to_string(i) + ".example", 300)));
  const dns::Query big = query("big.example", dns::kTypeTxt);
  const Bytes answer = ResponseBuilder(1, "big.example", dns::kTypeTxt).answerTxt(300, 2400).build();
  const int need = static_cast<int>((answer.size() + 127) / 128);
  TEST_ASSERT_TRUE(need > 2 * kMax);
  int tries = 1;
  for (uint64_t before = 0; !put(big, answer); tries++) {
    TEST_ASSERT_EQUAL(before + kMax, c->stats().evictions);
    before = c->stats().evictions;
    TEST_ASSERT_TRUE(tries < 5);
  }
  TEST_ASSERT_EQUAL((need + kMax - 1) / kMax, tries);  // each try kept what it had freed
  TEST_ASSERT_TRUE(c->lookup(big, out, sizeof(out)) > 0);
  TEST_ASSERT_EQUAL(65 - need, c->stats().entries);
}

// The answer has grown and doesn't fit at the first try: the old one stays until the new one is there.
static void test_an_old_answer_stays_until_the_new_one_fits() {
  for (const bool oldest : {false, true}) {  // the next to go, by time and by use
    cache::CacheConfig cfg;
    cfg.maxEntries = 64;
    cfg.arenaBytes = 64 * cache::ResponseCache::kBlockSize;
    makeCache(cfg);
    const dns::Query q = query("grown.example", dns::kTypeTxt);
    const Bytes small = ResponseBuilder(1, "grown.example", dns::kTypeTxt).answerTxt(10, 20).build();
    const Bytes big = ResponseBuilder(1, "grown.example", dns::kTypeTxt).answerTxt(300, 1600).build();
    if (oldest) TEST_ASSERT_TRUE(put(q, small));
    for (int i = 0; i < 63; i++) {
      const std::string n = "n" + std::to_string(i) + ".example";
      TEST_ASSERT_TRUE(put(query(n), answerA(n, i % 2 ? 20 : 300)));
    }
    if (!oldest) TEST_ASSERT_TRUE(put(q, small));
    TEST_ASSERT_EQUAL(0, c->stats().freeBlocks);
    fakeClock.advanceMs(30000);
    bool stale = false;
    TEST_ASSERT_FALSE(put(q, big));
    TEST_ASSERT_EQUAL(cache::ResponseCache::kMaxEvictions, c->stats().evictions);
    TEST_ASSERT_EQUAL(small.size(), c->lookupStale(q, out, sizeof(out), stale));
    TEST_ASSERT_TRUE(stale);
    TEST_ASSERT_TRUE(put(q, big));
    TEST_ASSERT_EQUAL(big.size(), c->lookupStale(q, out, sizeof(out), stale));
    TEST_ASSERT_FALSE(stale);
    // Only expired ones had to go.
    for (int i = 0; i < 63; i += 2)
      TEST_ASSERT_TRUE(c->lookup(query("n" + std::to_string(i) + ".example"), out, sizeof(out)) > 0);
  }
}

int main(int, char**) {
  UNITY_BEGIN();
  RUN_TEST(test_the_work_for_one_answer_is_limited);
  RUN_TEST(test_an_old_answer_stays_until_the_new_one_fits);
  RUN_TEST(test_an_expired_answer_stays_for_a_day);
  RUN_TEST(test_a_fresh_answer_is_not_called_old);
  RUN_TEST(test_the_wall_clock_does_not_matter);
  RUN_TEST(test_old_negative_answers);
  RUN_TEST(test_old_answers_with_and_without_dnssec_stay_apart);
  RUN_TEST(test_what_holds_now_replaces_an_old_answer_an_error_does_not);
  RUN_TEST(test_expired_answers_go_first);
  RUN_TEST(test_no_fresh_answer_goes_before_an_expired_one);
  RUN_TEST(test_compact_pool_size_and_index_limits);
  RUN_TEST(test_unrepresentable_cache_is_disabled);
  RUN_TEST(test_checking_disabled_answers_are_not_cached);
  RUN_TEST(test_hit_returns_answer_with_aged_ttl);
  RUN_TEST(test_a_look_changes_nothing);
  RUN_TEST(test_entry_expires_exactly_at_ttl);
  RUN_TEST(test_ttl_is_clamped_to_configured_bounds);
  RUN_TEST(test_lru_evicts_least_recently_used_entry);
  RUN_TEST(test_payload_memory_pressure_evicts_until_it_fits);
  RUN_TEST(test_payload_spanning_blocks_round_trips_exactly);
  RUN_TEST(test_negative_answers_use_soa_and_caps);
  RUN_TEST(test_never_caches_servfail_truncated_or_zero_ttl);
  RUN_TEST(test_refuses_answers_still_carrying_opt);
  RUN_TEST(test_refuses_answer_for_a_different_question);
  RUN_TEST(test_keys_separate_type_and_do_bit_but_ignore_case);
  RUN_TEST(test_question_at_payload_block_boundaries);
  RUN_TEST(test_compressed_question_in_later_payload_block);
  RUN_TEST(test_repeated_hits_keep_lru_order);
  RUN_TEST(test_reuse_hash_for_interleaved_misses_and_expired_entries);
  RUN_TEST(test_reused_hash_keeps_exact_question_validation);
  RUN_TEST(test_rewrite_target_reuses_its_own_hash);
  RUN_TEST(test_invalid_hash_falls_back_to_recomputing);
  RUN_TEST(test_reinsert_replaces_existing_entry);
  RUN_TEST(test_clear_empties_and_restores_memory);
  RUN_TEST(test_many_inserts_keep_accounting_consistent);
  return UNITY_END();
}
