// Tests for the query log (lib/core/diag/query_log, query_log_api): the byte ring, the
// privacy levels, paging and filters, and the JSON answer of GET /api/log.

#include <unity.h>

#include <atomic>
#include <chrono>
#include <cstring>
#include <deque>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "diag/query_log.h"
#include "diag/query_log_api.h"
#include "fakes/fake_clock.h"
#include "util/json.h"

using diag::LogQuery;
using diag::QueryLog;
using diag::QueryLogInfo;
using diag::QueryLogLevel;
using diag::QueryOutcome;
using diag::QueryRecord;

static FakeClock fakeClock;

void setUp() {
  fakeClock = FakeClock{};
}
void tearDown() {}

namespace {

class StdLock final : public hal::ILock {
 public:
  void lock() override {
    m_.lock();
    locks++;
  }
  void unlock() override { m_.unlock(); }
  uint32_t locks = 0;

 private:
  std::mutex m_;
};

struct Fixture {
  explicit Fixture(size_t cap, QueryLogLevel level = QueryLogLevel::kFull, uint32_t reset = 100,
                   uint32_t firstSeq = 1)
      : mem(cap, 0xEE), log(mem.data(), cap, lock, fakeClock, level, reset, firstSeq) {}
  StdLock lock;
  std::vector<uint8_t> mem;
  QueryLog log;
};

struct TextBuffer {
  std::string text;
  size_t limit = SIZE_MAX;
  size_t length() const { return text.size(); }
  bool reserve(size_t n) {
    if (n > limit) return false;
    text.reserve(n);
    return true;
  }
  bool concat(const char* data, size_t len) {
    text.append(data, len);
    return true;
  }
};

uint32_t ip(uint8_t a, uint8_t b, uint8_t c, uint8_t d) {
  const uint8_t bytes[4] = {a, b, c, d};
  uint32_t v;
  memcpy(&v, bytes, 4);
  return v;
}

const uint32_t kPhone = ip(192, 168, 1, 20);
const uint32_t kTv = ip(192, 168, 1, 31);

void add(QueryLog& log, const std::string& name, uint32_t client = kPhone,
         QueryOutcome outcome = QueryOutcome::kForwarded, uint16_t qtype = 1) {
  log.record(client, name.c_str(), name.size(), qtype, outcome, 0, 7);
}

std::vector<QueryRecord> all(QueryLog& log) {
  std::vector<QueryRecord> v;
  QueryLog::Cursor c;
  log.open(c);
  QueryRecord r;
  while (log.older(c, r)) v.push_back(r);
  return v;
}

std::string json(QueryLog& log, const LogQuery& q, int* alive = nullptr) {
  TextBuffer b;
  TEST_ASSERT_TRUE(diag::writeQueryLogJson(b, log, q, fakeClock.monotonicMs(), [&] {
    if (alive) ++*alive;
  }));
  return b.text;
}

struct Page {
  bool available = false, more = false;
  std::string level;
  uint32_t newest = 0, reset = 0;
  struct Row {
    uint32_t seq = 0, age = 0, type = 0, rcode = 0, ms = 0;
    std::string client, name, outcome;
  };
  std::vector<Row> rows;
};

// Reads the answer back with the strict JSON reader; any other key fails the test.
Page parse(const std::string& text) {
  Page p;
  util::JsonReader r(text.data(), text.size());
  char key[24], s[600];
  TEST_ASSERT_TRUE(r.beginObject());
  while (r.nextKey(key, sizeof(key))) {
    const std::string k = key;
    if (k == "available") {
      TEST_ASSERT_TRUE(r.readBool(p.available));
    } else if (k == "more") {
      TEST_ASSERT_TRUE(r.readBool(p.more));
    } else if (k == "level") {
      TEST_ASSERT_TRUE(r.readString(s, sizeof(s)));
      p.level = s;
    } else if (k == "newest") {
      TEST_ASSERT_TRUE(r.readU32(p.newest));
    } else if (k == "reset") {
      TEST_ASSERT_TRUE(r.readU32(p.reset));
    } else {
      TEST_ASSERT_EQUAL_STRING("records", key);
      TEST_ASSERT_TRUE(r.beginArray());
      while (r.nextElement()) {
        Page::Row row;
        TEST_ASSERT_TRUE(r.beginObject());
        while (r.nextKey(key, sizeof(key))) {
          const std::string f = key;
          uint32_t* n = f == "seq"     ? &row.seq
                        : f == "ageMs" ? &row.age
                        : f == "qtype" ? &row.type
                        : f == "rcode" ? &row.rcode
                        : f == "ms"    ? &row.ms
                                       : nullptr;
          std::string* t = f == "client"    ? &row.client
                           : f == "name"    ? &row.name
                           : f == "outcome" ? &row.outcome
                                            : nullptr;
          TEST_ASSERT_TRUE_MESSAGE(n || t, key);
          if (n) TEST_ASSERT_TRUE(r.readU32(*n));
          if (t) {
            TEST_ASSERT_TRUE(r.readString(s, sizeof(s)));
            *t = s;
          }
        }
        p.rows.push_back(row);
      }
    }
  }
  TEST_ASSERT_TRUE_MESSAGE(r.ok() && r.atEnd(), text.c_str());
  return p;
}

Page get(QueryLog& log, std::initializer_list<std::pair<const char*, const char*>> params = {}) {
  LogQuery q;
  for (const auto& p : params)
    TEST_ASSERT_NULL_MESSAGE(diag::setLogParam(q, p.first, p.second, strlen(p.second)), p.first);
  return parse(json(log, q));
}

bool bad(const char* key, const std::string& value) {
  LogQuery q;
  return diag::setLogParam(q, key, value.data(), value.size()) != nullptr;
}

}  // namespace

// ---- the ring --------------------------------------------------------------------

static void test_record_keeps_every_field() {
  Fixture f(4096);
  fakeClock.advanceMs(5000);
  f.log.record(kPhone, "ads.example.com", 15, 65, QueryOutcome::kBlocked, 3, 12);
  const auto v = all(f.log);
  TEST_ASSERT_EQUAL(1, v.size());
  TEST_ASSERT_EQUAL_UINT32(1, v[0].seq);
  TEST_ASSERT_TRUE(v[0].atMs == fakeClock.monotonicMs());
  TEST_ASSERT_EQUAL_HEX32(kPhone, v[0].client);
  TEST_ASSERT_EQUAL(65, v[0].qtype);
  TEST_ASSERT_EQUAL(static_cast<int>(QueryOutcome::kBlocked), static_cast<int>(v[0].outcome));
  TEST_ASSERT_EQUAL(3, v[0].rcode);
  TEST_ASSERT_EQUAL(12, v[0].durationMs);
  TEST_ASSERT_EQUAL(15, v[0].nameLen);
  TEST_ASSERT_EQUAL_STRING("ads.example.com", v[0].name);
}

static void test_a_record_says_that_the_profile_of_the_device_decided() {
  Fixture f(4096);
  f.log.record(kPhone, "a.example", 9, 1, QueryOutcome::kFailed, 2, 1);
  f.log.record(kPhone, "b.example", 9, 1, QueryOutcome::kBlocked, 0, 1, diag::QueryReason::kClosed);
  f.log.record(kPhone, "c.example", 9, 1, QueryOutcome::kRewritten, 0, 1, diag::QueryReason::kProfile);
  const auto v = all(f.log);
  TEST_ASSERT_EQUAL(static_cast<int>(diag::QueryReason::kProfile), static_cast<int>(v[0].reason));
  TEST_ASSERT_EQUAL(static_cast<int>(QueryOutcome::kRewritten), static_cast<int>(v[0].outcome));
  TEST_ASSERT_EQUAL(static_cast<int>(diag::QueryReason::kClosed), static_cast<int>(v[1].reason));
  TEST_ASSERT_EQUAL(static_cast<int>(QueryOutcome::kBlocked), static_cast<int>(v[1].outcome));
  TEST_ASSERT_EQUAL(static_cast<int>(diag::QueryReason::kNone), static_cast<int>(v[2].reason));
  TextBuffer out;
  diag::writeQueryLogJson(out, f.log, diag::LogQuery{}, fakeClock.monotonicMs(), [] {});
  TEST_ASSERT_NOT_NULL(
      strstr(out.text.c_str(), "\"outcome\":\"rewritten\",\"rcode\":0,\"ms\":1,\"by\":\"profile\"}"));
  TEST_ASSERT_NOT_NULL(
      strstr(out.text.c_str(), "\"outcome\":\"blocked\",\"rcode\":0,\"ms\":1,\"by\":\"closed\"}"));
  TEST_ASSERT_NOT_NULL(
      strstr(out.text.c_str(), "\"outcome\":\"failed\",\"rcode\":2,\"ms\":1}"));  // as before
}

static void test_a_record_says_where_the_answer_led() {
  Fixture f(4096);
  const std::string longest(dns::kMaxNameText, 'x');
  const auto refused = [&](const std::string& name, const std::string& to, diag::QueryReason why) {
    f.log.record(kPhone, name.c_str(), name.size(), 1, QueryOutcome::kBlocked, 0, 1, why, to.c_str(),
                 to.size());
  };
  add(f.log, "before.example");
  refused("m.shop.example", "x.tracker.example", diag::QueryReason::kCname);
  refused(longest, longest, diag::QueryReason::kProfile);
  refused("evil.example", "192.168.1.1", diag::QueryReason::kRebind);
  add(f.log, "after.example");
  const auto v = all(f.log);
  TEST_ASSERT_EQUAL(5, v.size());
  TEST_ASSERT_EQUAL_STRING("after.example", v[0].name);
  TEST_ASSERT_EQUAL_STRING("", v[0].target);
  TEST_ASSERT_EQUAL_STRING("192.168.1.1", v[1].target);
  TEST_ASSERT_EQUAL_STRING(longest.c_str(), v[2].name);
  TEST_ASSERT_EQUAL_STRING(longest.c_str(), v[2].target);
  TEST_ASSERT_EQUAL_STRING("m.shop.example", v[3].name);
  TEST_ASSERT_EQUAL_STRING("x.tracker.example", v[3].target);
  TEST_ASSERT_EQUAL(static_cast<int>(QueryOutcome::kBlocked), static_cast<int>(v[3].outcome));
  TEST_ASSERT_EQUAL(static_cast<int>(diag::QueryReason::kCname), static_cast<int>(v[3].reason));
  TEST_ASSERT_EQUAL_STRING("before.example", v[4].name);
  LogQuery q;
  TEST_ASSERT_NULL(diag::setLogParam(q, "q", "tracker.example", 15));  // somebody looks for the tracker
  const std::string text = json(f.log, q);
  TEST_ASSERT_NOT_NULL(strstr(text.c_str(), "\"by\":\"cname\",\"leadsTo\":\"x.tracker.example\"}],\"more\""));
  TEST_ASSERT_NULL(strstr(text.c_str(), "evil"));
  TEST_ASSERT_NOT_NULL(
      strstr(json(f.log, LogQuery{}).c_str(), "\"by\":\"rebind\",\"leadsTo\":\"192.168.1.1\"}"));
}

static void test_an_old_answer_is_shown_as_one() {
  Fixture f(4096);
  f.log.record(kPhone, "shop.example", 12, 1, QueryOutcome::kCached, 0, 3, diag::QueryReason::kStale);
  TEST_ASSERT_NOT_NULL(strstr(json(f.log, LogQuery{}).c_str(), "\"outcome\":\"cached\""));
  TEST_ASSERT_NOT_NULL(strstr(json(f.log, LogQuery{}).c_str(), "\"by\":\"stale\"}"));
}

static void test_duration_saturates_and_time_passes_32_bits() {
  Fixture f(4096);
  fakeClock.advanceMs(1ull << 33);  // ~99 days up: a quiet log can hold old records
  f.log.record(kPhone, "a.example", 9, 1, QueryOutcome::kForwarded, 0, 70000);
  TEST_ASSERT_EQUAL(65535, all(f.log)[0].durationMs);
  TEST_ASSERT_TRUE(all(f.log)[0].atMs == fakeClock.monotonicMs());
}

static void test_longest_and_empty_names() {
  Fixture f(1024);
  const std::string longest(dns::kMaxNameText, 'x');
  add(f.log, longest);
  add(f.log, "");  // the root (". NS")
  const auto v = all(f.log);
  TEST_ASSERT_EQUAL(2, v.size());
  TEST_ASSERT_EQUAL(0, v[0].nameLen);
  TEST_ASSERT_EQUAL_STRING(longest.c_str(), v[1].name);
  add(f.log, longest + "yy");  // never from the parser; cut, not overrun
  TEST_ASSERT_EQUAL(dns::kMaxNameText, all(f.log)[0].nameLen);
}

// Against a model: after every write the ring holds exactly the newest records that fit,
// whole, whatever the sizes and the wrap position.
static void test_ring_always_holds_the_newest_whole_records() {
  for (const size_t cap : {size_t{1024}, size_t{2048}, size_t{4096}}) {
    Fixture f(cap);
    std::deque<std::pair<std::string, std::string>> model;  // name, target
    size_t used = 0;
    uint32_t rnd = 12345;
    for (int i = 0; i < 3000; i++) {
      rnd = rnd * 1103515245u + 12345u;
      const size_t len = (rnd >> 16) % 8 ? (rnd >> 20) % 40 : dns::kMaxNameText - (rnd >> 20) % 3;
      const std::string name(len, static_cast<char>('a' + i % 26));
      std::string to;
      if (i % 3 == 0) to.assign(i % 21 ? static_cast<size_t>(i % 30) : dns::kMaxNameText, 't');
      f.log.record(kPhone + (static_cast<uint32_t>(i) << 8), name.c_str(), len,
                   1,  // the first byte stays 192
                   QueryOutcome::kBlocked, 0, 7, diag::QueryReason::kNone, to.c_str(), to.size());
      model.push_back({name, to});
      used += QueryLog::recordBytes(len, to.size());
      while (used > cap) {
        used -= QueryLog::recordBytes(model.front().first.size(), model.front().second.size());
        model.pop_front();
      }
      const auto v = all(f.log);
      TEST_ASSERT_EQUAL(model.size(), v.size());
      for (size_t k = 0; k < v.size(); k++) {
        TEST_ASSERT_EQUAL_UINT32(static_cast<uint32_t>(i + 1 - k), v[k].seq);
        TEST_ASSERT_EQUAL_HEX32(kPhone + ((static_cast<uint32_t>(i) - static_cast<uint32_t>(k)) << 8),
                                v[k].client);
        TEST_ASSERT_EQUAL_STRING(model[model.size() - 1 - k].first.c_str(), v[k].name);
        TEST_ASSERT_EQUAL_STRING(model[model.size() - 1 - k].second.c_str(), v[k].target);
      }
    }
  }
}

static void test_capacity_is_rounded_down_and_never_overrun() {
  Fixture f(1500);  // 1024 used; ASan and the guard bytes watch the rest
  for (int i = 0; i < 200; i++) add(f.log, std::string(static_cast<size_t>(i), 'n'));
  for (size_t i = 1024; i < f.mem.size(); i++) TEST_ASSERT_EQUAL_HEX8(0xEE, f.mem[i]);
  TEST_ASSERT_TRUE(all(f.log).size() >= 3);
}

static void test_typical_capacity() {
  Fixture f(QueryLog::kDefaultBytes);
  const std::string name(28, 'd');
  for (int i = 0; i < 20000; i++) add(f.log, name);
  TEST_ASSERT_TRUE(all(f.log).size() >= 4800);
}

static void test_without_memory_everything_is_a_no_op() {
  StdLock lock;
  QueryLog none(nullptr, QueryLog::kDefaultBytes, lock, fakeClock, QueryLogLevel::kFull, 5);
  uint8_t tiny[64];
  QueryLog small(tiny, sizeof(tiny), lock, fakeClock, QueryLogLevel::kFull, 5);
  for (QueryLog* log : {&none, &small}) {
    add(*log, "a.example");
    log->clear();
    log->setLevel(QueryLogLevel::kOff);
    TEST_ASSERT_FALSE(log->available());
    TEST_ASSERT_EQUAL(0, all(*log).size());
    const Page p = get(*log);
    TEST_ASSERT_FALSE(p.available);
    TEST_ASSERT_EQUAL_STRING("off", p.level.c_str());
    TEST_ASSERT_EQUAL(0, p.rows.size());
  }
}

static void test_own_lookups_are_not_recorded() {
  Fixture f(4096);
  add(f.log, "pool.ntp.org", ip(127, 0, 0, 1));
  add(f.log, "pool.ntp.org", ip(127, 8, 0, 1));
  TEST_ASSERT_EQUAL(0, all(f.log).size());
  TEST_ASSERT_EQUAL_UINT32(0, get(f.log).newest);
}

// ---- privacy ---------------------------------------------------------------------

static bool contains(const std::vector<uint8_t>& mem, const std::string& what) {
  return std::string(mem.begin(), mem.end()).find(what) != std::string::npos;
}

static void test_filter_by_a_device_with_several_addresses() {
  // It had .20 until 5000 and has .31 since; somebody else had .31 before.
  diag::LogQuery q;
  q.client = kTv;
  q.times[0] = {kTv, 5000, UINT64_MAX};
  q.times[1] = {kPhone, 0, 5000};
  const auto hit = [&q](uint32_t client, uint64_t atMs) {
    diag::QueryRecord r;
    r.client = client;
    r.atMs = atMs;
    return diag::matches(q, r);
  };
  TEST_ASSERT_TRUE(hit(kTv, 4000));  // without times the address alone decides
  TEST_ASSERT_FALSE(hit(kPhone, 4000));
  q.timeCount = 2;
  TEST_ASSERT_TRUE(hit(kTv, 5000));
  TEST_ASSERT_FALSE(hit(kTv, 4999));
  TEST_ASSERT_TRUE(hit(kPhone, 4999));
  TEST_ASSERT_FALSE(hit(kPhone, 5000));
  TEST_ASSERT_FALSE(hit(0, 6000));
}

static void test_anonymous_level_never_stores_the_client() {
  Fixture f(1024, QueryLogLevel::kAnon);
  add(f.log, "private.example", kPhone);
  TEST_ASSERT_EQUAL_HEX32(0, all(f.log)[0].client);
  TEST_ASSERT_TRUE(contains(f.mem, "private.example"));
  TEST_ASSERT_FALSE(contains(f.mem, std::string(reinterpret_cast<const char*>(&kPhone), 4)));
  const Page p = get(f.log);
  TEST_ASSERT_EQUAL_STRING("anon", p.level.c_str());
  TEST_ASSERT_EQUAL_STRING("", p.rows[0].client.c_str());
  TEST_ASSERT_EQUAL(0, get(f.log, {{"client", "192.168.1.20"}}).rows.size());
}

static void test_off_level_stores_nothing() {
  Fixture f(1024, QueryLogLevel::kOff);
  add(f.log, "private.example");
  TEST_ASSERT_FALSE(contains(f.mem, "private.example"));
  const Page p = get(f.log);
  TEST_ASSERT_TRUE(p.available);
  TEST_ASSERT_EQUAL_STRING("off", p.level.c_str());
  TEST_ASSERT_EQUAL_UINT32(0, p.newest);
}

static void test_stricter_level_erases_at_once_and_looser_keeps() {
  const QueryLogLevel levels[] = {QueryLogLevel::kFull, QueryLogLevel::kAnon, QueryLogLevel::kOff};
  for (const QueryLogLevel from : levels)
    for (const QueryLogLevel to : levels) {
      Fixture f(1024, from);
      add(f.log, "before.example");
      const size_t had = all(f.log).size();
      f.log.setLevel(to);
      const bool stricter = to > from;
      TEST_ASSERT_EQUAL(stricter ? 0 : had, all(f.log).size());
      if (stricter) TEST_ASSERT_FALSE(contains(f.mem, "before.example"));  // gone from RAM too
      TEST_ASSERT_EQUAL_UINT32(stricter ? 101 : 100, get(f.log).reset);
      // A query that was in flight during the switch ends now: the new level applies.
      add(f.log, "inflight.example", kTv);
      const auto v = all(f.log);
      if (to == QueryLogLevel::kOff) {
        TEST_ASSERT_EQUAL(0, v.size());
        TEST_ASSERT_FALSE(contains(f.mem, "inflight.example"));
      } else {
        TEST_ASSERT_EQUAL_STRING("inflight.example", v[0].name);
        TEST_ASSERT_EQUAL_HEX32(to == QueryLogLevel::kAnon ? 0 : kTv, v[0].client);
      }
    }
}

static void test_clear_wipes_a_wrapped_ring_and_keeps_counting() {
  Fixture f(1024);
  for (int i = 0; i < 100; i++) add(f.log, "secret.example");
  f.log.clear();
  for (size_t i = 0; i < 1024; i++) TEST_ASSERT_EQUAL_HEX8(0, f.mem[i]);
  Page p = get(f.log);
  TEST_ASSERT_EQUAL_UINT32(101, p.reset);
  TEST_ASSERT_EQUAL_UINT32(100, p.newest);  // `since` from before the clear stays valid
  add(f.log, "after.example");
  p = get(f.log, {{"since", "100"}});
  TEST_ASSERT_EQUAL(1, p.rows.size());
  TEST_ASSERT_EQUAL_UINT32(101, p.rows[0].seq);
}

static void test_boot_clears_what_an_earlier_boot_left_in_the_buffer() {
  Fixture f(1024);  // PSRAM keeps its contents over a software restart
  for (size_t i = 0; i < 1024; i++) TEST_ASSERT_EQUAL_HEX8(0, f.mem[i]);
}

// The wipe runs in pieces with the lock released between them: records written meanwhile
// must survive it.
static void test_wipe_spares_records_written_meanwhile() {
  Fixture f(4096);
  std::atomic<bool> stop{false};
  std::thread writer([&] {
    while (!stop.load()) add(f.log, "concurrent.example");
  });
  for (int i = 0; i < 300; i++) {
    f.log.clear();
    for (const QueryRecord& r : all(f.log)) {
      TEST_ASSERT_EQUAL(18, r.nameLen);
      TEST_ASSERT_EQUAL_STRING("concurrent.example", r.name);
      TEST_ASSERT_EQUAL_HEX32(kPhone, r.client);
    }
  }
  stop = true;
  writer.join();
}

// ---- outcome ---------------------------------------------------------------------

static void test_outcome_follows_the_reply_that_was_built() {
  uint8_t reply[12] = {0, 1, 0x81, 0x80};
  uint8_t rcode = 9;
  const auto end = [&](QueryOutcome o, uint8_t rc, size_t len) {
    reply[3] = static_cast<uint8_t>(0x80 | rc);
    return static_cast<int>(diag::finalOutcome(o, reply, len, rcode));
  };
  TEST_ASSERT_EQUAL(static_cast<int>(QueryOutcome::kBlocked), end(QueryOutcome::kBlocked, 0, 12));
  TEST_ASSERT_EQUAL(0, rcode);
  TEST_ASSERT_EQUAL(static_cast<int>(QueryOutcome::kLocal), end(QueryOutcome::kLocal, 3, 12));
  TEST_ASSERT_EQUAL(3, rcode);
  // An upstream that answered SERVFAIL did answer, for a rewrite's target too.
  TEST_ASSERT_EQUAL(static_cast<int>(QueryOutcome::kForwarded), end(QueryOutcome::kForwarded, 2, 12));
  TEST_ASSERT_EQUAL(static_cast<int>(QueryOutcome::kRewritten), end(QueryOutcome::kRewritten, 2, 12));
  TEST_ASSERT_EQUAL(2, rcode);
  TEST_ASSERT_EQUAL(static_cast<int>(QueryOutcome::kRewritten), end(QueryOutcome::kRewritten, 3, 12));
  TEST_ASSERT_EQUAL(static_cast<int>(QueryOutcome::kFailed), end(QueryOutcome::kFailed, 5, 12));
  TEST_ASSERT_EQUAL(5, rcode);
  // No reply could be built: the client got nothing.
  TEST_ASSERT_EQUAL(static_cast<int>(QueryOutcome::kFailed), end(QueryOutcome::kCached, 0, 0));
  TEST_ASSERT_EQUAL(2, rcode);
}

// ---- API: parameters -------------------------------------------------------------

static void test_parameters_are_checked() {
  for (const char* v : {"", "-1", "+1", " 1", "1 ", "0x1", "4294967296", "99999999999999999999", "abc"}) {
    TEST_ASSERT_TRUE_MESSAGE(bad("since", v), v);
    TEST_ASSERT_TRUE_MESSAGE(bad("before", v), v);
    TEST_ASSERT_TRUE_MESSAGE(bad("limit", v), v);
  }
  TEST_ASSERT_FALSE(bad("since", "0"));
  TEST_ASSERT_FALSE(bad("before", "4294967295"));
  TEST_ASSERT_TRUE(bad("limit", "0"));
  TEST_ASSERT_FALSE(bad("limit", "1"));
  TEST_ASSERT_FALSE(bad("limit", "100"));
  TEST_ASSERT_TRUE(bad("limit", "101"));
  for (const char* v : {"", "192.168.1", "192.168.1.256", "0.0.0.0", "fd00::1", "192.168.1.1 "})
    TEST_ASSERT_TRUE_MESSAGE(bad("client", v), v);
  TEST_ASSERT_TRUE(bad("outcome", ""));
  TEST_ASSERT_TRUE(bad("outcome", "Blocked"));
  for (const char* v : {"blocked", "banned", "rewritten", "local", "cached", "forwarded", "failed"})
    TEST_ASSERT_FALSE_MESSAGE(bad("outcome", v), v);
  TEST_ASSERT_FALSE(bad("q", ""));  // an empty search box
  TEST_ASSERT_FALSE(bad("q", std::string(253, 'a')));
  TEST_ASSERT_TRUE(bad("q", std::string(254, 'a')));
  TEST_ASSERT_TRUE(bad("q", std::string("a\0b", 3)));
  TEST_ASSERT_TRUE(bad("q", "a\nb"));
  TEST_ASSERT_TRUE(bad("q", "caf\xc3\xa9"));
  TEST_ASSERT_TRUE(bad("limt", "5"));  // a typo must not look like an unfiltered answer
}

// ---- API: answers ----------------------------------------------------------------

static void test_answer_is_newest_first_with_ages() {
  Fixture f(4096);
  add(f.log, "first.example");
  fakeClock.advanceMs(1500);
  f.log.record(kTv, "second.example", 14, 28, QueryOutcome::kBlocked, 0, 3);
  fakeClock.advanceMs(250);
  const Page p = get(f.log);
  TEST_ASSERT_TRUE(p.available);
  TEST_ASSERT_FALSE(p.more);
  TEST_ASSERT_EQUAL_STRING("full", p.level.c_str());
  TEST_ASSERT_EQUAL_UINT32(2, p.newest);
  TEST_ASSERT_EQUAL_UINT32(100, p.reset);
  TEST_ASSERT_EQUAL(2, p.rows.size());
  TEST_ASSERT_EQUAL_UINT32(2, p.rows[0].seq);
  TEST_ASSERT_EQUAL_UINT32(250, p.rows[0].age);
  TEST_ASSERT_EQUAL_UINT32(1750, p.rows[1].age);
  TEST_ASSERT_EQUAL_STRING("192.168.1.31", p.rows[0].client.c_str());
  TEST_ASSERT_EQUAL_STRING("second.example", p.rows[0].name.c_str());
  TEST_ASSERT_EQUAL_STRING("blocked", p.rows[0].outcome.c_str());
  TEST_ASSERT_EQUAL_UINT32(28, p.rows[0].type);
  TEST_ASSERT_EQUAL_UINT32(3, p.rows[0].ms);
}

static void test_names_are_escaped() {
  Fixture f(4096);
  add(f.log, "a\"b\\c</script>.example");
  add(f.log, "");
  LogQuery q;
  TEST_ASSERT_NOT_NULL(strstr(json(f.log, q).c_str(), "\"a\\\"b\\\\c</script>.example\""));
  const Page p = get(f.log);
  TEST_ASSERT_EQUAL_STRING(".", p.rows[0].name.c_str());
  TEST_ASSERT_EQUAL_STRING("a\"b\\c</script>.example", p.rows[1].name.c_str());
}

static void test_filters() {
  Fixture f(8192);
  add(f.log, "ads.example.com", kPhone, QueryOutcome::kBlocked);
  add(f.log, "www.example.com", kTv, QueryOutcome::kCached);
  add(f.log, "ads.example.net", kTv, QueryOutcome::kBlocked);
  TEST_ASSERT_EQUAL(2, get(f.log, {{"client", "192.168.1.31"}}).rows.size());
  TEST_ASSERT_EQUAL(2, get(f.log, {{"q", "ADS."}}).rows.size());
  TEST_ASSERT_EQUAL(2, get(f.log, {{"q", ".com"}}).rows.size());
  TEST_ASSERT_EQUAL(3, get(f.log, {{"q", ""}}).rows.size());
  TEST_ASSERT_EQUAL(0, get(f.log, {{"q", "ads.example.com.longer"}}).rows.size());
  TEST_ASSERT_EQUAL(2, get(f.log, {{"outcome", "blocked"}}).rows.size());
  const Page p = get(f.log, {{"client", "192.168.1.31"}, {"q", "ads"}, {"outcome", "blocked"}});
  TEST_ASSERT_EQUAL(1, p.rows.size());
  TEST_ASSERT_EQUAL_UINT32(3, p.rows[0].seq);
  TEST_ASSERT_EQUAL_UINT32(3, p.newest);  // of the log, not of the matches
}

static void test_limit_and_more() {
  Fixture f(16384);
  for (int i = 0; i < 120; i++) add(f.log, i % 2 ? "odd.example" : "even.example");
  TEST_ASSERT_EQUAL(50, get(f.log).rows.size());
  TEST_ASSERT_TRUE(get(f.log).more);
  TEST_ASSERT_EQUAL(100, get(f.log, {{"limit", "100"}}).rows.size());
  // `more` counts matches only: 60 even names.
  TEST_ASSERT_TRUE(get(f.log, {{"q", "even"}, {"limit", "59"}}).more);
  TEST_ASSERT_FALSE(get(f.log, {{"q", "even"}, {"limit", "60"}}).more);
  // ...and only those after `since`.
  TEST_ASSERT_FALSE(get(f.log, {{"since", "110"}, {"limit", "10"}}).more);
  TEST_ASSERT_TRUE(get(f.log, {{"since", "109"}, {"limit", "10"}}).more);
}

static void test_paging_while_records_arrive_and_are_dropped() {
  Fixture f(8192);
  const size_t fits = 8192 / QueryLog::recordBytes(12);
  for (size_t i = 0; i < fits; i++) add(f.log, "page.example");
  const uint32_t first = get(f.log).newest;
  uint32_t expect = first, pages = 0;
  std::string before;
  while (true) {
    LogQuery q;
    TEST_ASSERT_NULL(diag::setLogParam(q, "limit", "20", 2));
    if (!before.empty()) TEST_ASSERT_NULL(diag::setLogParam(q, "before", before.c_str(), before.size()));
    const Page p = parse(json(f.log, q));
    for (const auto& r : p.rows) TEST_ASSERT_EQUAL_UINT32(expect--, r.seq);  // no gap, no repeat
    pages++;
    if (!p.more) break;
    before = std::to_string(p.rows.back().seq);
    for (int k = 0; k < 7; k++) add(f.log, "page.example");  // each drops an old one
  }
  TEST_ASSERT_TRUE(pages > 5);
  // It read down to the oldest record still there, which had moved up meanwhile.
  TEST_ASSERT_TRUE(expect + 1 <= all(f.log).back().seq && expect + 1 > 1);
  // What arrived meanwhile is exactly what `since` returns.
  const Page fresh = get(f.log, {{"since", std::to_string(first).c_str()}, {"limit", "100"}});
  TEST_ASSERT_EQUAL((pages - 1) * 7, fresh.rows.size());
  // Paging before a record long dropped: empty, not an error.
  TEST_ASSERT_EQUAL(0, get(f.log, {{"before", "2"}}).rows.size());
}

static void test_reader_survives_being_overtaken() {
  Fixture f(1024);
  for (int i = 0; i < 30; i++) add(f.log, "old.example");
  QueryLog::Cursor c;
  QueryRecord r;
  f.log.open(c);
  TEST_ASSERT_TRUE(f.log.older(c, r));
  for (int i = 0; i < 500; i++) add(f.log, "new.example.org");
  TEST_ASSERT_FALSE(f.log.older(c, r));  // everything older is gone: the end, not garbage
  f.log.open(c);
  TEST_ASSERT_TRUE(f.log.older(c, r));
  f.log.clear();
  TEST_ASSERT_FALSE(f.log.older(c, r));
}

static void test_sequence_wrap() {
  Fixture f(4096, QueryLogLevel::kFull, 100, 0xFFFFFFFDu);
  for (int i = 0; i < 6; i++) add(f.log, "wrap.example");  // ...FD FE FF 0 1 2
  Page p = get(f.log);
  TEST_ASSERT_EQUAL_UINT32(2, p.newest);
  TEST_ASSERT_EQUAL(6, p.rows.size());
  TEST_ASSERT_EQUAL_UINT32(0xFFFFFFFDu, p.rows[5].seq);
  p = get(f.log, {{"since", "4294967294"}});
  TEST_ASSERT_EQUAL(4, p.rows.size());
  TEST_ASSERT_EQUAL_UINT32(0xFFFFFFFFu, p.rows[3].seq);
  p = get(f.log, {{"before", "1"}});
  TEST_ASSERT_EQUAL(4, p.rows.size());
  TEST_ASSERT_EQUAL_UINT32(0, p.rows[0].seq);
}

static void test_scan_work_is_bounded_and_feeds_the_watchdog() {
  Fixture f(65536);
  for (int i = 0; i < 5000; i++) add(f.log, "x");
  const size_t held = all(f.log).size();
  LogQuery q;
  TEST_ASSERT_NULL(diag::setLogParam(q, "q", "nothing-matches", 15));
  int alive = 0;
  f.lock.locks = 0;
  TEST_ASSERT_EQUAL(0, parse(json(f.log, q, &alive)).rows.size());
  TEST_ASSERT_TRUE(f.lock.locks >= held);      // one record per lock, never the whole scan
  TEST_ASSERT_TRUE(f.lock.locks <= held + 2);  // and the ring is walked once
  TEST_ASSERT_TRUE(alive >= static_cast<int>(held / 64));
  // `since` stops the scan as soon as it is reached: a poll stays cheap on a full log.
  LogQuery poll;
  const std::string newest = std::to_string(get(f.log).newest - 1);
  TEST_ASSERT_NULL(diag::setLogParam(poll, "since", newest.c_str(), newest.size()));
  f.lock.locks = 0;
  TEST_ASSERT_EQUAL(1, parse(json(f.log, poll)).rows.size());
  TEST_ASSERT_TRUE(f.lock.locks <= 4);
}

static void test_largest_answer_is_bounded() {
  Fixture f(65536);
  for (int i = 0; i < 300; i++) add(f.log, std::string(253, '"'), ip(192, 168, 100, 100));
  LogQuery q;
  TEST_ASSERT_NULL(diag::setLogParam(q, "limit", "100", 3));
  TEST_ASSERT_TRUE(json(f.log, q).size() < 66 * 1024);
  TextBuffer b;
  b.limit = 4096;
  TEST_ASSERT_FALSE(diag::writeQueryLogJson(b, f.log, q, 0, [] {}));  // out of memory: 503
}

// ---- threads ---------------------------------------------------------------------

// Every field of a record follows from its client number, so a torn or mixed-up record
// can't pass. Three writers as on the device (dns_io, dns_tcp, dns_up), a small ring
// that wraps constantly, and a reader that is overtaken all the time.
static void writeDerived(QueryLog& log, uint32_t n) {
  char name[dns::kMaxNameText];
  const size_t len = n % 7 ? n % 60 : dns::kMaxNameText - n % 5;
  memset(name, static_cast<int>('a' + n % 26), len);
  log.record(0x80000000u | (n << 8) | 10, name, len, static_cast<uint16_t>(n * 31),
             static_cast<QueryOutcome>(n % diag::kQueryOutcomes), static_cast<uint8_t>(n % 16), n % 60000);
}

static bool derivedIntact(const QueryRecord& r) {
  const uint32_t n = (r.client & 0x7FFFFFFFu) >> 8;
  const size_t len = n % 7 ? n % 60 : dns::kMaxNameText - n % 5;
  if ((r.client & 0x800000FFu) != 0x8000000Au || r.nameLen != len ||
      r.qtype != static_cast<uint16_t>(n * 31) ||
      static_cast<uint32_t>(r.outcome) != n % diag::kQueryOutcomes || r.rcode != n % 16 ||
      r.durationMs != n % 60000 || r.name[len] != 0)
    return false;
  for (size_t i = 0; i < len; i++)
    if (r.name[i] != static_cast<char>('a' + n % 26)) return false;
  return true;
}

static void test_no_torn_record_with_three_writers_and_a_reader() {
  Fixture f(2048);
  constexpr uint32_t kPerWriter = 40000;
  // On a busy machine the writers could be done before the reader had its first turn. So they go on
  // until it has been through the ring once while they write; a broken reader must not hang the test.
  const auto giveUp = std::chrono::steady_clock::now() + std::chrono::seconds(20);
  std::atomic<bool> readOnce{false};
  std::atomic<uint32_t> written{0};
  std::vector<std::thread> writers;
  std::atomic<int> running{3};
  for (uint32_t w = 0; w < 3; w++)
    writers.emplace_back([&, w] {
      uint32_t i = 0;
      while (i < kPerWriter || (!readOnce.load() && std::chrono::steady_clock::now() < giveUp))
        writeDerived(f.log, i++ * 3 + w);
      written += i;
      running--;
    });
  uint32_t torn = 0, outOfOrder = 0, read = 0, longest = 0;
  while (running.load() > 0) {
    QueryLog::Cursor c;
    const QueryLogInfo info = f.log.open(c);
    QueryRecord r;
    uint32_t next = info.newest, pass = 0;
    while (pass <= 2048 && f.log.older(c, r)) {  // more than fit: it would never end
      if (!derivedIntact(r)) torn++;
      if (r.seq != next--) outOfOrder++;
      pass++;
    }
    read += pass;
    if (pass > longest) longest = pass;
    if (pass) readOnce = true;
  }
  for (auto& t : writers) t.join();
  TEST_ASSERT_EQUAL_UINT32(0, torn);
  TEST_ASSERT_EQUAL_UINT32(0, outOfOrder);
  TEST_ASSERT_TRUE(read > 0);
  TEST_ASSERT_TRUE(longest <= 2048 / QueryLog::recordBytes(0));
  TEST_ASSERT_EQUAL_UINT32(written.load(), get(f.log).newest);  // exactly one each
}

// The switch to a stricter level is atomic with the erase: whatever order the threads
// run in, no record written under the old level is ever readable afterwards.
static void test_level_switch_races_with_writers() {
  Fixture f(2048);
  std::atomic<bool> stop{false};
  std::vector<std::thread> writers;
  for (int w = 0; w < 3; w++)
    writers.emplace_back([&] {
      while (!stop.load()) add(f.log, "race.example", kPhone);
    });
  uint32_t leaked = 0;
  for (int i = 0; i < 500; i++) {
    f.log.setLevel(QueryLogLevel::kFull);
    std::this_thread::yield();
    f.log.setLevel(QueryLogLevel::kAnon);
    for (const QueryRecord& r : all(f.log)) leaked += r.client != 0;
    f.log.setLevel(QueryLogLevel::kOff);
    leaked += static_cast<uint32_t>(all(f.log).size());
  }
  stop = true;
  for (auto& t : writers) t.join();
  TEST_ASSERT_EQUAL_UINT32(0, leaked);
}

int main(int, char**) {
  UNITY_BEGIN();
  RUN_TEST(test_record_keeps_every_field);
  RUN_TEST(test_a_record_says_that_the_profile_of_the_device_decided);
  RUN_TEST(test_a_record_says_where_the_answer_led);
  RUN_TEST(test_an_old_answer_is_shown_as_one);
  RUN_TEST(test_duration_saturates_and_time_passes_32_bits);
  RUN_TEST(test_longest_and_empty_names);
  RUN_TEST(test_ring_always_holds_the_newest_whole_records);
  RUN_TEST(test_capacity_is_rounded_down_and_never_overrun);
  RUN_TEST(test_typical_capacity);
  RUN_TEST(test_without_memory_everything_is_a_no_op);
  RUN_TEST(test_own_lookups_are_not_recorded);
  RUN_TEST(test_filter_by_a_device_with_several_addresses);
  RUN_TEST(test_anonymous_level_never_stores_the_client);
  RUN_TEST(test_off_level_stores_nothing);
  RUN_TEST(test_stricter_level_erases_at_once_and_looser_keeps);
  RUN_TEST(test_clear_wipes_a_wrapped_ring_and_keeps_counting);
  RUN_TEST(test_boot_clears_what_an_earlier_boot_left_in_the_buffer);
  RUN_TEST(test_wipe_spares_records_written_meanwhile);
  RUN_TEST(test_outcome_follows_the_reply_that_was_built);
  RUN_TEST(test_parameters_are_checked);
  RUN_TEST(test_answer_is_newest_first_with_ages);
  RUN_TEST(test_names_are_escaped);
  RUN_TEST(test_filters);
  RUN_TEST(test_limit_and_more);
  RUN_TEST(test_paging_while_records_arrive_and_are_dropped);
  RUN_TEST(test_reader_survives_being_overtaken);
  RUN_TEST(test_sequence_wrap);
  RUN_TEST(test_scan_work_is_bounded_and_feeds_the_watchdog);
  RUN_TEST(test_largest_answer_is_bounded);
  RUN_TEST(test_no_torn_record_with_three_writers_and_a_reader);
  RUN_TEST(test_level_switch_races_with_writers);
  return UNITY_END();
}
