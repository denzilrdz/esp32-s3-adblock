// Tests for lib/core/diag/dns_check ("Is it working?"): which of the one-time names arrived,
// from which address, and what a flood or a wrong name can't do. The simulation at the end
// runs whole devices: one DNS server, two, a router in between, secure DNS, lost packets.

#include <unity.h>

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <random>
#include <set>
#include <string>
#include <thread>
#include <vector>

#include "diag/dns_check.h"
#include "fakes/dns_builder.h"
#include "fakes/fake_clock.h"
#include "fakes/fake_random.h"

using diag::DnsCheck;
using testdns::Bytes;

namespace {

class StdLock final : public hal::ILock {
 public:
  void lock() override {
    m_.lock();
    taken++;
  }
  void unlock() override { m_.unlock(); }
  size_t taken = 0;

 private:
  std::mutex m_;
};

const std::string kHost = "someone.github.io";
const std::string kZone = "check." + kHost;

uint32_t ip(uint8_t a, uint8_t b, uint8_t c, uint8_t d) {
  const uint8_t bytes[4] = {a, b, c, d};
  uint32_t v;
  memcpy(&v, bytes, 4);  // network byte order
  return v;
}
const uint32_t kPhone = ip(192, 168, 1, 50), kLaptop = ip(192, 168, 1, 51), kRouter = ip(192, 168, 1, 1);
const uint32_t kSelf = ip(127, 0, 0, 1);

struct Board {
  FakeClock clock;
  FakeRandom random;
  StdLock lock;
  DnsCheck check;
  explicit Board(const char* url = "https://Someone.github.io/adblock/") : check(url, clock, random, lock) {}

  std::string start(uint32_t client) {
    DnsCheck::Id id;
    TEST_ASSERT_TRUE(check.start(client, id));
    return id;
  }
  bool inZone(const std::string& name) {
    dns::Query q;
    TEST_ASSERT_TRUE(dns::makeSelfQuery(name.c_str(), dns::kTypeA, q));
    return check.inZone(q);
  }
  // The reply to a query for `name`; empty if it isn't in the zone.
  Bytes ask(const std::string& name, uint32_t client, uint16_t type = dns::kTypeA, bool tcp = false,
            const testdns::QueryOpts& opts = {}) {
    const Bytes pkt = testdns::makeQuery(name, type, opts);
    dns::Query q;
    TEST_ASSERT_TRUE(dns::parseQuery(pkt.data(), pkt.size(), q) == dns::ParseStatus::kOk);
    if (!check.inZone(q)) return {};
    Bytes out(512);
    out.resize(check.answer(q, client, tcp, out.data(), out.size()));
    TEST_ASSERT_TRUE(out.size() > 0);
    return out;
  }
  DnsCheck::Result result(const std::string& id, uint32_t client) {
    DnsCheck::Result r;
    TEST_ASSERT_TRUE(check.result(id.c_str(), id.size(), client, r) == DnsCheck::Lookup::kOk);
    return r;
  }
  DnsCheck::Lookup lookup(const std::string& id, uint32_t client) {
    DnsCheck::Result r;
    return check.result(id.c_str(), id.size(), client, r);
  }
};

std::string name(const std::string& id, int n) {
  return id + "-" + std::to_string(n) + "." + kZone;
}
int rcode(const Bytes& reply) {
  return testdns::get16(reply, 2) & 0x0F;
}
int answers(const Bytes& reply) {
  return testdns::get16(reply, 6);
}
int count(const DnsCheck::Result& r, bool DnsCheck::Result::Name::* what) {
  return static_cast<int>(
      std::count_if(std::begin(r.names), std::end(r.names), [&](const auto& n) { return n.*what; }));
}
constexpr auto kSame = &DnsCheck::Result::Name::same;
constexpr auto kOther = &DnsCheck::Result::Name::other;
constexpr auto kTcp = &DnsCheck::Result::Name::tcp;

std::string json(const std::string& id, const DnsCheck::Result& r, bool blocking = true,
                 bool banned = false) {
  char out[diag::kCheckJsonMax];
  const size_t n = diag::writeCheckJson(id.c_str(), r, blocking, banned, out, sizeof(out));
  TEST_ASSERT_EQUAL(strlen(out), n);
  return out;
}

}  // namespace

void setUp() {}
void tearDown() {}

// ---- zone and names

static void test_the_zone_belongs_to_the_update_site() {
  const auto zone = [](const char* url) { return std::string(Board(url).check.zone()); };
  TEST_ASSERT_EQUAL_STRING("check.someone.github.io", zone("https://Someone.github.io/adblock/").c_str());
  TEST_ASSERT_EQUAL_STRING("check.ads.example.org", zone("http://ads.example.org:8765/").c_str());
  // Nothing public below these: no check, and no name is special.
  const std::string longHost = "https://" + std::string(63, 'a') + ".example/";
  for (const char* url :
       {"http://192.168.1.5:8765/", "http://localhost/", "", "nonsense", "https:///x", "https://a b.example/",
        "https://example./", "https://.example/", longHost.c_str()}) {
    Board b(url);
    DnsCheck::Id id;
    TEST_ASSERT_EQUAL_STRING_MESSAGE("", b.check.zone(), url);
    TEST_ASSERT_FALSE(b.check.start(kPhone, id));
    TEST_ASSERT_FALSE(b.inZone("www.example.com"));
  }
}

static void test_the_update_site_itself_is_an_ordinary_name() {
  Board b;
  TEST_ASSERT_TRUE(b.inZone(kZone));
  TEST_ASSERT_TRUE(b.inZone("x." + kZone));
  TEST_ASSERT_TRUE(b.inZone("a.b." + kZone));
  // Updates and blocklists come from there.
  TEST_ASSERT_FALSE(b.inZone(kHost));
  TEST_ASSERT_FALSE(b.inZone("www." + kHost));
  TEST_ASSERT_FALSE(b.inZone("x" + kZone));     // another label
  TEST_ASSERT_FALSE(b.inZone(kZone + ".lan"));  // with a search suffix
  TEST_ASSERT_FALSE(b.inZone("github.io"));
  TEST_ASSERT_FALSE(b.inZone("com"));
}

static void test_ids() {
  Board b;
  std::set<std::string> ids;
  for (int i = 0; i < 200; i++) {
    const std::string id = b.start(kPhone);
    TEST_ASSERT_EQUAL(DnsCheck::kIdLen, id.size());
    for (char c : id) TEST_ASSERT_TRUE((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9'));
    ids.insert(id);
  }
  TEST_ASSERT_EQUAL(200, ids.size());
  std::set<char> used;
  for (const std::string& id : ids) used.insert(id.begin(), id.end());
  TEST_ASSERT_EQUAL(36, used.size());  // fewer would make them easier to guess
}

static void test_a_name_is_seen_from_the_same_address() {
  Board b;
  const std::string id = b.start(kPhone);
  b.ask(name(id, 1), kPhone);
  b.ask(name(id, 6), kPhone);
  const auto r = b.result(id, kPhone);
  TEST_ASSERT_TRUE(r.names[0].same && r.names[5].same);
  TEST_ASSERT_EQUAL(2, count(r, kSame));
  TEST_ASSERT_EQUAL(0, count(r, kOther));
  TEST_ASSERT_EQUAL(0, count(r, kTcp));
}

static void test_only_the_lookup_for_an_ipv4_address_counts() {
  // A browser asks for A, AAAA and often HTTPS. If any of them counted, a device that takes two
  // DNS servers in turn would often get six of six although a part goes elsewhere.
  Board b;
  const std::string id = b.start(kPhone);
  for (uint16_t type : {dns::kTypeAaaa, dns::kTypeHttps, dns::kTypeAny}) {
    TEST_ASSERT_EQUAL(0, rcode(b.ask(name(id, 1), kPhone, type, true)));  // answered all the same
    b.ask(name(id, 1), kRouter, type);
  }
  auto r = b.result(id, kPhone);
  TEST_ASSERT_FALSE(r.names[0].same || r.names[0].other || r.names[0].tcp);
  b.ask(name(id, 1), kPhone);
  r = b.result(id, kPhone);
  TEST_ASSERT_TRUE(r.names[0].same && !r.names[0].other && !r.names[0].tcp);
}

static void test_other_addresses() {
  Board b;
  const std::string id = b.start(kPhone);
  b.ask(name(id, 1), kRouter);
  b.ask(name(id, 1), kLaptop);  // the first other address stays
  b.ask(name(id, 2), kRouter);
  b.ask(name(id, 2), kPhone);
  const auto r = b.result(id, kPhone);
  TEST_ASSERT_TRUE(!r.names[0].same && r.names[0].other);
  TEST_ASSERT_EQUAL_UINT32(kRouter, r.names[0].via);
  TEST_ASSERT_TRUE(r.names[1].same && r.names[1].other);
}

static void test_upper_case_is_the_same_name_and_is_echoed() {
  Board b;
  const std::string id = b.start(kPhone);
  std::string mixed = name(id, 3);
  for (size_t i = 0; i < mixed.size(); i += 2)
    if (mixed[i] >= 'a' && mixed[i] <= 'z') mixed[i] = static_cast<char>(mixed[i] - 32);
  const Bytes reply = b.ask(mixed, kPhone);
  Bytes wire;
  testdns::putName(wire, mixed);
  TEST_ASSERT_EQUAL_MEMORY(wire.data(), reply.data() + 12, wire.size());
  TEST_ASSERT_TRUE(b.result(id, kPhone).names[2].same);
}

static void test_wrong_names_count_for_nobody() {
  Board b;
  const std::string id = b.start(kPhone);
  std::string wrong = id;
  wrong[0] = wrong[0] == 'a' ? 'b' : 'a';
  for (const std::string& n :
       {name(wrong, 1), name(id, 0), name(id, 7), name(id, 11), id + "." + kZone, id + "-1x." + kZone,
        id + "_1." + kZone, id + "-." + kZone, "x." + name(id, 1), kZone, "-1." + kZone}) {
    const Bytes reply = b.ask(n, kPhone);
    TEST_ASSERT_EQUAL_MESSAGE(3, rcode(reply), n.c_str());  // NXDOMAIN, never forwarded
    TEST_ASSERT_EQUAL(0, answers(reply));
  }
  TEST_ASSERT_EQUAL(0, count(b.result(id, kPhone), kSame));
}

static void test_the_boards_own_lookups_do_not_count() {
  Board b;
  const std::string id = b.start(kPhone), own = b.start(kSelf);
  b.ask(name(id, 1), kSelf);
  b.ask(name(own, 1), kSelf);
  TEST_ASSERT_EQUAL(0, count(b.result(id, kPhone), kOther));
  TEST_ASSERT_EQUAL(0, count(b.result(own, kSelf), kSame));
}

static void test_tcp_is_noted() {
  Board b;
  const std::string id = b.start(kPhone);
  b.ask(name(id, 1), kPhone, dns::kTypeA, true);
  b.ask(name(id, 2), kPhone);
  b.ask(name(id, 2), kRouter, dns::kTypeA, true);
  const auto r = b.result(id, kPhone);
  TEST_ASSERT_TRUE(r.names[0].tcp && r.names[1].tcp);
  TEST_ASSERT_EQUAL(2, count(r, kTcp));
}

// ---- the reply

static void test_reply_is_the_one_of_a_blocked_name() {
  Board b;
  const std::string id = b.start(kPhone);
  testdns::QueryOpts edns;
  edns.edns = true;
  for (uint16_t type : {dns::kTypeA, dns::kTypeAaaa, dns::kTypeHttps, dns::kTypeAny}) {
    const Bytes reply = b.ask(name(id, 1), kPhone, type, false, edns);
    const Bytes pkt = testdns::makeQuery(name(id, 1), type, edns);
    dns::Query q;
    dns::parseQuery(pkt.data(), pkt.size(), q);
    uint8_t want[512];
    dns::BlockedReplyOptions opt;
    opt.ttl = DnsCheck::kTtl;
    opt.ede = dns::kEdeNone;  // it isn't blocked
    const size_t n = dns::buildBlockedReply(q, opt, want, sizeof(want));
    TEST_ASSERT_EQUAL(n, reply.size());
    TEST_ASSERT_EQUAL_MEMORY(want, reply.data(), n);
    TEST_ASSERT_EQUAL(0, rcode(reply));
    TEST_ASSERT_EQUAL(type == dns::kTypeA || type == dns::kTypeAaaa ? 1 : 0, answers(reply));
  }
}

static void test_reply_to_all_other_names() {
  Board b;
  const std::string n = "old." + kZone;
  const Bytes reply = b.ask(n, kPhone), pkt = testdns::makeQuery(n, dns::kTypeA, {});
  dns::Query q;
  dns::parseQuery(pkt.data(), pkt.size(), q);
  uint8_t want[512];
  const size_t len = dns::buildNegativeReply(q, dns::Rcode::kNxDomain, DnsCheck::kTtl, want, sizeof(want));
  TEST_ASSERT_EQUAL(len, reply.size());
  TEST_ASSERT_EQUAL_MEMORY(want, reply.data(), len);
}

// ---- time and room

static void test_a_check_ends_after_a_minute() {
  Board b;
  const std::string id = b.start(kPhone);
  b.ask(name(id, 1), kPhone);
  b.clock.advanceMs(DnsCheck::kLifeMs - 1);
  TEST_ASSERT_EQUAL(0, rcode(b.ask(name(id, 2), kPhone)));
  TEST_ASSERT_EQUAL_UINT32(1, b.result(id, kPhone).leftMs);
  TEST_ASSERT_EQUAL(2, count(b.result(id, kPhone), kSame));
  b.clock.advanceMs(1);
  TEST_ASSERT_EQUAL(3, rcode(b.ask(name(id, 3), kPhone)));
  TEST_ASSERT_TRUE(b.lookup(id, kPhone) == DnsCheck::Lookup::kUnknown);
}

static void test_a_new_check_replaces_the_oldest() {
  Board b;
  std::vector<std::string> ids;
  for (size_t i = 0; i < DnsCheck::kMaxChecks; i++) {
    ids.push_back(b.start(kPhone));
    b.ask(name(ids.back(), 1), kPhone);
    b.clock.advanceMs(1000);
  }
  for (const std::string& id : ids) TEST_ASSERT_TRUE(b.lookup(id, kPhone) == DnsCheck::Lookup::kOk);
  const std::string next = b.start(kPhone);
  TEST_ASSERT_TRUE(b.lookup(ids[0], kPhone) == DnsCheck::Lookup::kUnknown);
  TEST_ASSERT_EQUAL(3, rcode(b.ask(name(ids[0], 2), kPhone)));
  for (size_t i = 1; i < ids.size(); i++) TEST_ASSERT_EQUAL(1, count(b.result(ids[i], kPhone), kSame));
  TEST_ASSERT_EQUAL(0, count(b.result(next, kPhone), kSame));  // nothing left of the old one
  // One that is over goes before any that still runs.
  b.clock.advanceMs(DnsCheck::kLifeMs - 2500);  // ends ids[1] only
  const std::string later = b.start(kPhone);
  for (const std::string& id : {ids[2], ids[3], next, later})
    TEST_ASSERT_TRUE(b.lookup(id, kPhone) == DnsCheck::Lookup::kOk);
}

static void test_two_devices_at_once() {
  Board b;
  const std::string phone = b.start(kPhone), laptop = b.start(kLaptop);
  for (int n = 1; n <= 6; n++) {
    b.ask(name(phone, n), kPhone);
    if (n <= 3) b.ask(name(laptop, n), kLaptop);
  }
  TEST_ASSERT_EQUAL(6, count(b.result(phone, kPhone), kSame));
  TEST_ASSERT_EQUAL(3, count(b.result(laptop, kLaptop), kSame));
  TEST_ASSERT_EQUAL(0, count(b.result(laptop, kLaptop), kOther));
  // "Same" would be wrong for anybody else.
  TEST_ASSERT_TRUE(b.lookup(phone, kLaptop) == DnsCheck::Lookup::kOtherClient);
}

static void test_odd_ids_are_unknown() {
  Board b;
  const std::string id = b.start(kPhone);
  for (const std::string& odd :
       {std::string(), id.substr(1), id + "a", std::string(DnsCheck::kIdLen, '\0'), std::string(500, 'a')})
    TEST_ASSERT_TRUE(b.lookup(odd, kPhone) == DnsCheck::Lookup::kUnknown);
}

static void test_a_flood_disturbs_nobody() {
  Board b;
  const std::string id = b.start(kPhone);
  b.ask(name(id, 1), kPhone);
  FakeRandom guess;
  for (int i = 0; i < 20000; i++) {
    char g[32];
    snprintf(g, sizeof(g), "%06x%06x", static_cast<unsigned>(guess.next32() & 0xFFFFFF),
             static_cast<unsigned>(guess.next32() & 0xFFFFFF));
    TEST_ASSERT_EQUAL(3, rcode(b.ask(name(g, 1 + i % 6), kLaptop)));
  }
  const auto r = b.result(id, kPhone);
  TEST_ASSERT_EQUAL(1, count(r, kSame));
  TEST_ASSERT_EQUAL(0, count(r, kOther));
}

static void test_size_and_locking() {
  TEST_ASSERT_TRUE(sizeof(DnsCheck) < 512);
  // Ordinary names never touch the lock, nor do names that can't be a check's.
  Board b;
  const std::string id = b.start(kPhone);
  const size_t before = b.lock.taken;
  TEST_ASSERT_EQUAL(0, b.ask("www.example.com", kPhone).size());
  b.ask("www." + kZone, kPhone);
  TEST_ASSERT_EQUAL(before, b.lock.taken);
  b.ask(name(id, 1), kPhone);
  TEST_ASSERT_EQUAL(before + 1, b.lock.taken);
}

static void test_several_tasks() {
  Board b;
  const std::string id = b.start(kPhone);
  std::vector<std::thread> tasks;
  for (int t = 0; t < 2; t++)
    tasks.emplace_back([&b, &id, t] {
      for (int i = 0; i < 2000; i++) {
        const std::string n = name(id, 1 + (i + t) % 6);
        dns::Query q;
        dns::makeSelfQuery(n.c_str(), dns::kTypeA, q);
        uint8_t out[512];
        b.check.answer(q, t ? kRouter : kPhone, t != 0, out, sizeof(out));
      }
    });
  for (int i = 0; i < 2000; i++) {
    DnsCheck::Result r;
    b.check.result(id.c_str(), id.size(), kPhone, r);
  }
  for (std::thread& t : tasks) t.join();
  const auto r = b.result(id, kPhone);
  TEST_ASSERT_EQUAL(6, count(r, kSame));
  TEST_ASSERT_EQUAL(6, count(r, kOther));
}

// ---- JSON

static void test_json_of_the_start() {
  Board b;
  const DnsCheck::Id id = "abcdefgh1234";
  char out[diag::kCheckJsonMax];
  const size_t len = diag::writeCheckStartJson(b.check, id, out, sizeof(out));
  std::string want = "{\"id\":\"abcdefgh1234\",\"names\":[";
  for (int n = 1; n <= 6; n++) want += (n > 1 ? ",\"" : "\"") + name(id, n) + "\"";
  want += "],\"waitMs\":6000}";
  TEST_ASSERT_EQUAL_STRING(want.c_str(), out);
  TEST_ASSERT_EQUAL(want.size(), len);
  TEST_ASSERT_EQUAL(0, diag::writeCheckStartJson(b.check, id, out, want.size()));  // no room for the NUL
  // The longest zone.
  Board longest(("https://" + std::string(57, 'a') + ".example/").c_str());
  TEST_ASSERT_EQUAL(DnsCheck::kMaxZone, strlen(longest.check.zone()));
  TEST_ASSERT_TRUE(diag::writeCheckStartJson(longest.check, id, out, sizeof(out)) > 0);
}

static void test_json_of_the_result() {
  Board b;
  const std::string id = b.start(kPhone);
  const std::string head = "{\"id\":\"" + id + "\",\"asked\":6,";
  TEST_ASSERT_EQUAL_STRING((head + "\"seen\":0,\"same\":0,\"other\":0,\"tcp\":0,"
                                   "\"names\":[\"none\",\"none\",\"none\",\"none\",\"none\",\"none\"],"
                                   "\"via\":[],\"leftMs\":60000,\"blocking\":true,\"banned\":false}")
                               .c_str(),
                           json(id, b.result(id, kPhone)).c_str());
  b.ask(name(id, 1), kPhone);
  b.ask(name(id, 2), kRouter, dns::kTypeA, true);
  b.ask(name(id, 3), kPhone);
  b.ask(name(id, 3), kRouter);
  b.ask(name(id, 4), kLaptop);
  TEST_ASSERT_EQUAL_STRING((head + "\"seen\":4,\"same\":2,\"other\":2,\"tcp\":1,"
                                   "\"names\":[\"same\",\"other\",\"both\",\"other\",\"none\",\"none\"],"
                                   "\"via\":[\"192.168.1.1\",\"192.168.1.51\"],\"leftMs\":60000,"
                                   "\"blocking\":false,\"banned\":true}")
                               .c_str(),
                           json(id, b.result(id, kPhone), false, true).c_str());
}

static void test_the_longest_result_fits() {
  DnsCheck::Result r;
  for (size_t i = 0; i < DnsCheck::kNames; i++) {
    r.names[i].other = r.names[i].tcp = true;
    r.names[i].via = ip(192, 168, 100, static_cast<uint8_t>(200 + i));
  }
  r.leftMs = UINT32_MAX;
  const std::string all = json("abcdefgh1234", r);
  TEST_ASSERT_TRUE(all.find("192.168.100.205\"]") != std::string::npos);
  char small[100];
  TEST_ASSERT_EQUAL(0, diag::writeCheckJson("abcdefgh1234", r, true, false, small, sizeof(small)));
}

// ---- whole devices

namespace {

struct Device {
  uint32_t from = kPhone;  // where its lookups come from (a router that forwards them)
  int servers = 1;         // 2: the second one isn't the blocker
  bool secureDns = false;  // asks a server on the internet first
  bool asksAgain = false;  // Firefox: after NXDOMAIN there, the normal server too
  bool publicZone = true;  // the internet has an answer for the names (ours do)
  int lossPercent = 0;     // each way
};

DnsCheck::Result simulate(const Device& d, uint32_t seed) {
  Board b;
  std::mt19937 rng(seed);
  const auto lost = [&] { return static_cast<int>(rng() % 100) < d.lossPercent; };
  const std::string id = b.start(kPhone);
  for (int n = 1; n <= 6; n++) {
    if (d.secureDns && (d.publicZone || !d.asksAgain)) continue;
    for (uint16_t type : {dns::kTypeA, dns::kTypeAaaa, dns::kTypeHttps}) {
      int server = static_cast<int>(rng() % static_cast<uint32_t>(d.servers));
      for (int attempt = 0; attempt < 4; attempt++, server = (server + 1) % d.servers) {
        if (server == 1) break;                          // the other server has an answer
        if (lost()) continue;                            // the question
        b.ask(name(id, n), d.from, type, attempt == 3);  // the last one over TCP
        if (!lost()) break;                              // the reply
      }
    }
  }
  return b.result(id, kPhone);
}

}  // namespace

static void test_simulated_devices() {
  int some = 0, all = 0;
  for (uint32_t seed = 1; seed <= 200; seed++) {
    Device plain;
    TEST_ASSERT_EQUAL(6, count(simulate(plain, seed), kSame));
    Device lossy;
    lossy.lossPercent = 20;
    TEST_ASSERT_TRUE(count(simulate(lossy, seed), kSame) >= 5);
    Device routed;
    routed.from = kRouter;
    TEST_ASSERT_EQUAL(0, count(simulate(routed, seed), kSame));
    TEST_ASSERT_EQUAL(6, count(simulate(routed, seed), kOther));
    Device two;
    two.servers = 2;
    const int seen = count(simulate(two, seed), kSame);
    some += seen > 0 && seen < 6;
    all += seen == 6;
    Device secure;
    secure.secureDns = secure.asksAgain = true;
    TEST_ASSERT_EQUAL(0, count(simulate(secure, seed), kSame));
    // Why the names have to exist publicly: here the check would say "works".
    secure.publicZone = false;
    TEST_ASSERT_EQUAL(6, count(simulate(secure, seed), kSame));
  }
  // Two servers in turn: 6 of 6 by chance in 1 of 64 checks.
  printf("two servers: mixed answer in %d of 200 checks, 6 of 6 in %d\n", some, all);
  TEST_ASSERT_TRUE(some > 180 && all < 10);
}

// What every other query pays for this. Printed, not judged: it depends on the machine.
static void test_cost_for_ordinary_names() {
  Board b;
  std::vector<dns::Query> qs(4);
  const std::string names[] = {"www.example.com", "a.very.long.name.of.some.cdn.example.net", kHost,
                               "x.other." + kHost};
  for (size_t i = 0; i < qs.size(); i++) dns::makeSelfQuery(names[i].c_str(), dns::kTypeA, qs[i]);
  constexpr int kRounds = 5000000;
  volatile int hits = 0;
  const auto t0 = std::chrono::steady_clock::now();
  for (int i = 0; i < kRounds; i++) hits = hits + b.check.inZone(qs[static_cast<size_t>(i) & 3]);
  const auto ns = std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now() - t0);
  printf("inZone: %.2f ns per ordinary name; sizeof(DnsCheck) = %u here\n",
         static_cast<double>(ns.count()) / kRounds, static_cast<unsigned>(sizeof(DnsCheck)));
  TEST_ASSERT_EQUAL(0, hits);
}

int main(int, char**) {
  UNITY_BEGIN();
  RUN_TEST(test_the_zone_belongs_to_the_update_site);
  RUN_TEST(test_the_update_site_itself_is_an_ordinary_name);
  RUN_TEST(test_ids);
  RUN_TEST(test_a_name_is_seen_from_the_same_address);
  RUN_TEST(test_only_the_lookup_for_an_ipv4_address_counts);
  RUN_TEST(test_other_addresses);
  RUN_TEST(test_upper_case_is_the_same_name_and_is_echoed);
  RUN_TEST(test_wrong_names_count_for_nobody);
  RUN_TEST(test_the_boards_own_lookups_do_not_count);
  RUN_TEST(test_tcp_is_noted);
  RUN_TEST(test_reply_is_the_one_of_a_blocked_name);
  RUN_TEST(test_reply_to_all_other_names);
  RUN_TEST(test_a_check_ends_after_a_minute);
  RUN_TEST(test_a_new_check_replaces_the_oldest);
  RUN_TEST(test_two_devices_at_once);
  RUN_TEST(test_odd_ids_are_unknown);
  RUN_TEST(test_a_flood_disturbs_nobody);
  RUN_TEST(test_size_and_locking);
  RUN_TEST(test_several_tasks);
  RUN_TEST(test_json_of_the_start);
  RUN_TEST(test_json_of_the_result);
  RUN_TEST(test_the_longest_result_fits);
  RUN_TEST(test_simulated_devices);
  RUN_TEST(test_cost_for_ordinary_names);
  return UNITY_END();
}
