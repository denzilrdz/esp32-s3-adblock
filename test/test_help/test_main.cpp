// Tests for lib/core/help: the pause that a device makes for itself, the requests to the owner,
// and what a hostile host or a wrong input can't do. That the pause asks the profile at every
// lookup is tested in test_family/network_tests.cpp.

#include <unity.h>

#include <atomic>
#include <cstring>
#include <mutex>
#include <random>
#include <string>
#include <thread>
#include <vector>

#include "fakes/fake_clock.h"
#include "fakes/heap_memory.h"
#include "help/help_page.h"

using clients::DeviceStore;
using help::Answer;
using help::AskResult;
using help::HelpDesk;
using help::PauseResult;
using help::PauseState;
using help::Reply;
using help::Request;
using help::Situation;
using help::Visitor;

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

constexpr uint32_t kMin = 60 * 1000;
constexpr uint64_t kAnna = 0xa1, kBen = 0xb2;  // browsers

uint32_t ip(unsigned last, unsigned third = 1) {
  const uint8_t bytes[4] = {192, 168, static_cast<uint8_t>(third), static_cast<uint8_t>(last)};
  uint32_t v;
  memcpy(&v, bytes, 4);
  return v;
}
Visitor visitor(uint32_t address, uint8_t mac = 0, bool known = false) {
  Visitor v;
  v.key.ip = address;
  v.key.hasMac = mac != 0;
  v.key.mac[5] = mac;
  v.known = known;
  return v;
}

struct Desk {
  FakeClock clock;
  StdLock lock;
  HelpDesk desk{clock, lock};
  uint32_t wait = 0;
  Desk() { desk.setOn(true); }
  PauseResult pause(const Visitor& v) { return desk.pause(v, wait); }
  bool paused(const Visitor& v) { return desk.pausedFor(v.key) > 0; }
  AskResult ask(const Visitor& v, const std::string& name, uint64_t browser = kAnna) {
    return desk.ask(v, browser, name.c_str(), wait);
  }
  std::vector<Request> mine(uint64_t browser = kAnna) {
    Request r[HelpDesk::kShown];
    const size_t n = desk.requestsOf(browser, r);
    return std::vector<Request>(r, r + n);
  }
  std::vector<Request> all() {
    std::vector<Request> out;
    Request r;
    for (uint32_t at = 0; desk.next(at, r);) out.push_back(r);
    return out;
  }
};

struct Out {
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

template <typename T>
void same(T want, T got) {
  TEST_ASSERT_EQUAL(static_cast<int>(want), static_cast<int>(got));
}

}  // namespace

void setUp() {
  HeapMemory::reset();
}
void tearDown() {}

// ---- The pause

static void test_a_pause_holds_for_one_device_and_five_minutes() {
  Desk d;
  const Visitor v = visitor(ip(20), 1);
  TEST_ASSERT_FALSE(d.desk.anyPaused());
  same(PauseResult::kOk, d.pause(v));
  TEST_ASSERT_TRUE(d.desk.anyPaused());
  TEST_ASSERT_EQUAL_UINT32(300, d.desk.pausedFor(v.key));
  TEST_ASSERT_FALSE(d.paused(visitor(ip(21), 2)));
  TEST_ASSERT_TRUE(d.paused(visitor(ip(30), 1)));   // the device has a new address
  TEST_ASSERT_FALSE(d.paused(visitor(ip(20), 2)));  // the address has a new device
  TEST_ASSERT_FALSE(d.paused(visitor(ip(20))));
  d.clock.advanceMs(5 * kMin - 1);
  TEST_ASSERT_EQUAL_UINT32(1, d.desk.pausedFor(v.key));
  d.clock.advanceMs(1);
  TEST_ASSERT_FALSE(d.paused(v));
  TEST_ASSERT_FALSE(d.desk.anyPaused());  // the DNS tasks take no lock any more
}

static void test_four_pauses_an_hour() {
  Desk d;
  const Visitor v = visitor(ip(20), 1);
  for (int i = 0; i < 4; i++) {
    same(PauseResult::kOk, d.pause(v));
    d.clock.advanceMs(kMin);
    same(PauseResult::kOk, d.pause(v));  // runs already: neither longer nor counted
    TEST_ASSERT_EQUAL_UINT32(240, d.desk.pausedFor(v.key));
    d.desk.endPause(v);
    TEST_ASSERT_FALSE(d.desk.anyPaused());
    d.clock.advanceMs(9 * kMin);
  }
  same(PauseResult::kUsedUp, d.pause(v));
  TEST_ASSERT_EQUAL_UINT32(20 * 60, d.wait);
  same(PauseResult::kOk, d.pause(visitor(ip(21), 2)));
  d.clock.advanceMs(20 * kMin);
  same(PauseResult::kOk, d.pause(v));
  d.desk.endPause(v);
  same(PauseResult::kUsedUp, d.pause(v));  // the second one still counts
}

// Counted first by its address, then by its MAC, or with another one of the two.
static void test_another_identity_starts_no_new_count() {
  const auto refusedAs = [](const Visitor& first, const Visitor& then) {
    Desk d;
    for (int i = 0; i < 4; i++) d.pause(first), d.desk.endPause(first);
    return d.pause(then) == PauseResult::kUsedUp;
  };
  Visitor shared = visitor(ip(20), 1);
  shared.key.shared = true;
  TEST_ASSERT_TRUE(refusedAs(visitor(ip(20)), visitor(ip(20), 1)));     // recognised
  TEST_ASSERT_TRUE(refusedAs(visitor(ip(20), 1), visitor(ip(20))));     // not recognised yet
  TEST_ASSERT_TRUE(refusedAs(visitor(ip(20), 1), visitor(ip(99), 1)));  // new address
  TEST_ASSERT_TRUE(refusedAs(visitor(ip(20), 1), visitor(ip(20), 2)));  // new MAC
  TEST_ASSERT_TRUE(refusedAs(visitor(ip(20), 1), shared));
  TEST_ASSERT_FALSE(refusedAs(visitor(ip(20), 1), visitor(ip(21), 2)));  // somebody else
  // Step by step: every use counts for all that it may have been.
  Desk d;
  const Visitor steps[] = {visitor(ip(20)), visitor(ip(20), 1), visitor(ip(20), 2), visitor(ip(20), 3)};
  for (const Visitor& v : steps) {
    same(PauseResult::kOk, d.pause(v));
    d.desk.endPause(v);
  }
  same(PauseResult::kUsedUp, d.pause(visitor(ip(20), 4)));
}

static void test_a_repeater_with_one_mac_has_several_devices() {
  Desk d;
  Visitor a = visitor(ip(20), 1), b = visitor(ip(21), 1);
  a.key.shared = b.key.shared = true;
  d.pause(a);
  TEST_ASSERT_TRUE(d.paused(a));
  TEST_ASSERT_FALSE(d.paused(b));
  for (int i = 0; i < 4; i++) {
    same(PauseResult::kOk, d.pause(b));
    d.desk.endPause(b);
  }
  same(PauseResult::kUsedUp, d.pause(b));
  same(PauseResult::kOk, d.pause(a));
}

static void test_a_flood_of_addresses_leaves_room_for_known_devices() {
  Desk d;
  for (unsigned i = 1; i <= 16; i++) same(PauseResult::kOk, d.pause(visitor(ip(i, 7))));
  for (unsigned i = 17; i <= 200; i++) same(PauseResult::kBusy, d.pause(visitor(ip(i, 7))));
  same(PauseResult::kBusy, d.desk.canPause(visitor(ip(20)), d.wait));
  same(AskResult::kOk, d.ask(visitor(ip(20)), "shop.example"));  // a table of its own
  for (unsigned i = 1; i <= 16; i++) same(PauseResult::kOk, d.pause(visitor(ip(i), 0, true)));
  same(PauseResult::kBusy, d.pause(visitor(ip(17), 0, true)));  // full: no count is dropped
  TEST_ASSERT_TRUE(d.paused(visitor(ip(1, 7))));
  d.clock.advanceMs(60 * kMin);
  same(PauseResult::kOk, d.pause(visitor(ip(17))));
}

static void test_asking_uses_up_no_places_for_pausing() {
  Desk d;
  for (unsigned i = 1; i <= 200; i++) {
    d.ask(visitor(ip(i, 7)), "x.example", i);
    for (const Request& r : d.all()) d.desk.answer(r.id, Answer::kNo);
  }
  same(AskResult::kFull, d.ask(visitor(ip(20)), "x.example", 1020));
  same(PauseResult::kOk, d.pause(visitor(ip(20))));
}

static void test_switching_off_ends_everything() {
  Desk d;
  const Visitor v = visitor(ip(20));
  d.pause(v);
  d.ask(v, "shop.example");
  d.desk.setOn(false);
  TEST_ASSERT_FALSE(d.desk.anyPaused() || d.paused(v));
  TEST_ASSERT_EQUAL(0, d.desk.waiting());
  TEST_ASSERT_TRUE(d.pause(v) != PauseResult::kOk);
  TEST_ASSERT_TRUE(d.ask(v, "shop.example") != AskResult::kOk);
  d.desk.setOn(true);
  TEST_ASSERT_EQUAL(0, d.all().size());
  TEST_ASSERT_FALSE(d.paused(v));
}

// ---- The requests

static void test_a_request_and_its_answer() {
  Desk d;
  const Visitor v = visitor(ip(20), 1);
  same(AskResult::kOk, d.ask(v, "shop.example"));
  same(AskResult::kOk, d.ask(v, "shop.example"));  // the same one
  TEST_ASSERT_EQUAL(1, d.desk.waiting());
  d.clock.advanceSeconds(90);
  std::vector<Request> r = d.all();
  TEST_ASSERT_EQUAL(1, r.size());
  TEST_ASSERT_EQUAL_STRING("shop.example", r[0].name);
  TEST_ASSERT_EQUAL_UINT32(90, r[0].agoS);
  TEST_ASSERT_EQUAL_UINT32(ip(20), r[0].from.key.ip);
  TEST_ASSERT_FALSE(d.desk.answer(r[0].id + 1, Answer::kNo));
  TEST_ASSERT_FALSE(d.desk.answer(0, Answer::kNo));
  TEST_ASSERT_FALSE(d.desk.answer(r[0].id, Answer::kNone));
  TEST_ASSERT_TRUE(d.desk.answer(r[0].id, Answer::kHour));
  TEST_ASSERT_FALSE(d.desk.answer(r[0].id, Answer::kNo));  // once
  TEST_ASSERT_EQUAL(0, d.desk.waiting());
  d.clock.advanceSeconds(600);
  r = d.mine();
  TEST_ASSERT_EQUAL(1, r.size());
  same(Answer::kHour, r[0].answer);
  TEST_ASSERT_EQUAL_UINT32(3000, r[0].leftS);
  d.clock.advanceSeconds(3000);
  TEST_ASSERT_EQUAL(0, d.mine().size());
}

static void test_only_the_browser_that_asked_sees_it() {
  Desk d;
  const Visitor v = visitor(ip(20), 1);
  d.ask(v, "secret.example", kAnna);
  TEST_ASSERT_EQUAL(1, d.mine(kAnna).size());
  TEST_ASSERT_EQUAL(0, d.mine(kBen).size());  // somebody else behind the address
  // The same site from two people is two requests: each gets an answer.
  same(AskResult::kOk, d.ask(v, "secret.example", kBen));
  TEST_ASSERT_EQUAL(2, d.desk.waiting());
}

static void test_limits_for_one_device() {
  Desk d;
  const Visitor v = visitor(ip(20), 1, true);
  d.ask(v, "a.example");
  d.ask(v, "b.example");
  same(AskResult::kWaiting, d.ask(v, "c.example"));
  same(AskResult::kWaiting, d.ask(v, "c.example", kBen));            // another key is no way around
  same(AskResult::kWaiting, d.ask(visitor(ip(20)), "c.example"));    // nor not being recognised
  same(AskResult::kWaiting, d.ask(visitor(ip(9), 1), "c.example"));  // nor another address
  for (int i = 0; i < 3; i++) {
    for (const Request& r : d.all()) d.desk.answer(r.id, Answer::kNo);
    d.clock.advanceMs(kMin);
    same(AskResult::kOk, d.ask(v, "n" + std::to_string(i) + ".example"));
  }
  for (const Request& r : d.all()) d.desk.answer(r.id, Answer::kNo);
  same(AskResult::kTooOften, d.ask(v, "d.example"));
  TEST_ASSERT_EQUAL_UINT32(57 * 60, d.wait);
  d.clock.advanceMs(57 * kMin);
  same(AskResult::kOk, d.ask(v, "d.example"));
}

static void test_asking_again_after_an_answer_replaces_it() {
  Desk d;
  const Visitor v = visitor(ip(20));
  d.ask(v, "a.example");
  d.desk.answer(d.all()[0].id, Answer::kNo);
  same(AskResult::kOk, d.ask(v, "a.example"));
  TEST_ASSERT_EQUAL(1, d.all().size());
  same(Answer::kNone, d.all()[0].answer);
}

static void test_a_flood_pushes_out_nothing_that_waits() {
  Desk d;
  same(AskResult::kOk, d.ask(visitor(ip(20), 0, true), "school.example", 1020));
  int taken = 0;
  for (unsigned i = 1; i < 250; i++)
    for (const char* name : {"x.example", "y.example"})
      taken += d.ask(visitor(ip(i, 9)), name, i) == AskResult::kOk;
  TEST_ASSERT_EQUAL(8, taken);
  for (unsigned i = 21; i < 28; i++)
    same(AskResult::kOk, d.ask(visitor(ip(i), 0, true), "school.example", 1000 + i));
  same(AskResult::kFull, d.ask(visitor(ip(28), 0, true), "school.example", 1028));
  TEST_ASSERT_EQUAL(16, d.desk.waiting());
  // An answered one makes room, but one of a known device not for an unknown one.
  d.desk.answer(d.all().front().id, Answer::kNo);
  same(AskResult::kFull, d.ask(visitor(ip(250, 9)), "x.example", 250));
  same(AskResult::kOk, d.ask(visitor(ip(28), 0, true), "school.example", 1028));
  // The owner takes the flood away and keeps the rest.
  d.desk.clear(true);
  TEST_ASSERT_EQUAL(8, d.desk.waiting());
  for (const Request& r : d.all()) TEST_ASSERT_TRUE(r.from.known);
  d.desk.clear(false);
  TEST_ASSERT_EQUAL(0, d.all().size());
}

// A strange device with many addresses has all places that unknown devices can get, for an hour or
// two. The owner's button gives them back.
static void test_clearing_also_frees_the_places_of_unknown_devices() {
  for (const bool onlyUnknown : {true, false}) {
    Desk d;
    const Visitor guest = visitor(ip(20)), known = visitor(ip(21), 5, true);
    for (int i = 0; i < 4; i++) d.pause(known), d.desk.endPause(known);
    for (unsigned i = 1; i <= 16; i++) d.pause(visitor(ip(i, 7)));
    for (unsigned i = 1; i <= 16; i++) d.desk.endPause(visitor(ip(i, 7)));
    d.pause(visitor(ip(16, 7)));  // one runs
    for (unsigned i = 1; i <= 16; i++) {
      d.ask(visitor(ip(i, 7)), "x.example", i);
      for (const Request& r : d.all()) d.desk.answer(r.id, Answer::kNo);
    }
    same(PauseResult::kBusy, d.pause(guest));
    same(AskResult::kFull, d.ask(guest, "shop.example"));
    d.desk.clear(onlyUnknown);
    same(PauseResult::kOk, d.pause(guest));
    same(AskResult::kOk, d.ask(guest, "shop.example"));
    TEST_ASSERT_TRUE(d.paused(visitor(ip(16, 7))));  // what runs is no count: its owner sees the time
    same(PauseResult::kUsedUp, d.pause(known));      // a known device keeps its count
    d.clock.advanceMs(5 * kMin);
    TEST_ASSERT_FALSE(d.desk.anyPaused() && d.paused(visitor(ip(16, 7))));
    same(PauseResult::kOk, d.pause(visitor(ip(16, 7))));
  }
}

// Its count is gone, but its place isn't free.
static void test_a_pause_keeps_its_place_after_clearing() {
  Desk d;
  const Visitor guest = visitor(ip(20));
  d.pause(guest);
  d.desk.clear(true);
  for (unsigned i = 1; i < HelpDesk::kMaxVisitors; i++)
    same(PauseResult::kOk, d.pause(visitor(ip(i, 7), 0, true)));
  TEST_ASSERT_TRUE(d.paused(guest));
  same(PauseResult::kBusy, d.pause(visitor(ip(99, 7), 0, true)));
}

static void test_open_requests_are_forgotten() {
  Desk d;
  d.ask(visitor(ip(20)), "a.example", kAnna);
  d.ask(visitor(ip(21), 0, true), "a.example", kBen);
  d.clock.advanceSeconds(2 * 3600 - 1);
  TEST_ASSERT_EQUAL(2, d.desk.waiting());
  d.clock.advanceSeconds(1);
  TEST_ASSERT_EQUAL(1, d.desk.waiting());  // that of a device without a name goes first
  d.clock.advanceSeconds(22 * 3600);
  TEST_ASSERT_EQUAL(0, d.desk.waiting());
}

// Whatever happens in whatever order, the limits hold and nothing that waits disappears early.
static void test_random_use() {
  std::mt19937 rng(20261231);
  Desk d;
  struct Open {
    uint32_t id;
    uint64_t until;
  };
  std::vector<Open> open;
  for (int i = 0; i < 40000; i++) {
    const unsigned n = rng() % 40;
    const Visitor v = visitor(ip(1 + n), static_cast<uint8_t>(n % 3 ? n + 1 : 0), n % 4 == 0);
    switch (rng() % 6) {
      case 0: d.pause(v); break;
      case 1: d.desk.endPause(v); break;
      case 2:
      case 3: {
        const size_t before = d.desk.waiting();
        if (d.ask(v, "s" + std::to_string(rng() % 6) + ".example", rng() % 2) == AskResult::kOk &&
            d.desk.waiting() > before)
          open.push_back({d.all().back().id, d.clock.monotonicMs() + (v.known ? 24 : 2) * 60 * kMin});
        break;
      }
      case 4:
        if (!open.empty() && rng() % 3 == 0) {
          const size_t at = rng() % open.size();
          TEST_ASSERT_TRUE(d.desk.answer(open[at].id, Answer::kDone));
          open.erase(open.begin() + static_cast<std::ptrdiff_t>(at));
        }
        break;
      default: d.clock.advanceMs(rng() % (4 * kMin));
    }
    for (size_t k = open.size(); k-- > 0;)
      if (open[k].until <= d.clock.monotonicMs()) open.erase(open.begin() + static_cast<std::ptrdiff_t>(k));
    TEST_ASSERT_EQUAL(open.size(), d.desk.waiting());
    size_t paused = 0, unknown = 0, cursor = 0;
    uint32_t left;
    clients::DeviceKey who;
    while (d.desk.nextPaused(cursor, who, left)) {
      paused++;
      TEST_ASSERT_TRUE(left > 0 && left <= 300);
    }
    for (const Request& r : d.all()) unknown += !r.from.known;
    TEST_ASSERT_TRUE(paused <= HelpDesk::kMaxVisitors && unknown <= HelpDesk::kMaxRequests / 2);
    if (paused) TEST_ASSERT_TRUE(d.desk.anyPaused());
  }
}

static void test_dns_tasks_ask_while_pages_change_things() {
  Desk d;
  std::atomic<bool> stop{false};
  std::thread dns([&] {
    while (!stop)
      for (unsigned i = 1; i < 5; i++)
        if (d.desk.anyPaused()) (void)d.paused(visitor(ip(i)));
  });
  for (unsigned i = 0; i < 20000; i++) {
    const Visitor v = visitor(ip(1 + i % 5));
    d.pause(v);
    d.desk.endPause(v);
    if (i % 1000 == 0) d.desk.setOn(i % 2000 == 0);
  }
  stop = true;
  dns.join();
}

// ---- What comes in

static void test_sites() {
  char out[rules::kMaxRuleDomain + 1];
  const auto site = [&](const std::string& s) {
    return help::parseSite(s.c_str(), s.size(), out) ? std::string(out) : "-";
  };
  TEST_ASSERT_EQUAL_STRING("shop.example", site(" https://Shop.Example:8443/a?b=c ").c_str());
  for (const char* typed :
       {"shop.example/cart", "shop.example:8080", "shop.example?x", "shop.example:8080/a?b#c",
        "shop.example#top", " shop.example/a b ", "shop.example/https://other.example/"})
    TEST_ASSERT_EQUAL_STRING("shop.example", site(typed).c_str());
  for (const char* bad : {"shop.example:80a", "shop.example:", "a@shop.example", "/shop.example", ":80", "?x",
                          "b\xc3\xbc"
                          "cher.example",
                          "https://b\xc3\xbc"
                          "cher.example/"})
    TEST_ASSERT_EQUAL_STRING("-", site(bad).c_str());  // the page has sent the ASCII form
  TEST_ASSERT_EQUAL_STRING("shop.co.uk", site("shop.co.uk").c_str());
  TEST_ASSERT_EQUAL_STRING("someone.github.io", site("someone.github.io").c_str());
  TEST_ASSERT_EQUAL_STRING("xn--bcher-kva.example", site("xn--bcher-kva.example").c_str());
  TEST_ASSERT_EQUAL_STRING("go.com", site("go.com").c_str());
  // Names below them are somebody's own.
  for (const char* own :
       {"my-site-1.s3.amazonaws.com", "my.s3.eu-west-1.amazonaws.com", "x-1.eu-west-1.elb.amazonaws.com",
        "ec2-1-2-3-4.compute-1.amazonaws.com", "home.duckdns.org", "x.blob.core.windows.net",
        "app-abc.a.run.app", "x.nyc3.digitaloceanspaces.com", "s3.example", "www.shop.example",
        "device-metrics-us-2.amazon.com", "x.www.github.io"})
    TEST_ASSERT_EQUAL_STRING(own, site(own).c_str());
  TEST_ASSERT_EQUAL_STRING("t.co", site("t.co").c_str());
  for (const char* bad : {"duckdns.org",
                          "s3.amazonaws.com",
                          "s3.eu-west-1.amazonaws.com",
                          "s3-eu-west-1.amazonaws.com",
                          "s3-website.eu-central-1.amazonaws.com",
                          "s3.dualstack.us-east-1.amazonaws.com",
                          "eu-west-1.elb.amazonaws.com",
                          "compute-1.amazonaws.com",
                          "eu-west-1.compute.amazonaws.com",
                          "execute-api.us-east-1.amazonaws.com",
                          "amazonaws.com",
                          "https://Pages.dev/",
                          "web.app",
                          "blob.core.windows.net",
                          "a.run.app",
                          "storage.googleapis.com",
                          "ngrok-free.app",
                          "gitlab.io",
                          "nyc3.digitaloceanspaces.com",
                          "",
                          "com",
                          "localhost",
                          "co.uk",
                          "*.co.uk",
                          "https://com.au/",
                          "github.io",
                          "cloudfront.net",
                          "192.168.1.1",
                          "http://8.8.8.8/",
                          "a..b",
                          "<b>.example",
                          "b\xC3\xBC.example",
                          "a b.example",
                          "javascript:alert(1)",
                          "\"x\".example",
                          "a.example\nb.example"})
    TEST_ASSERT_EQUAL_STRING_MESSAGE("-", site(bad).c_str(), bad);
  TEST_ASSERT_EQUAL_STRING("-", site(std::string(300, 'a') + ".example").c_str());
  TEST_ASSERT_EQUAL_STRING("", out);
}

static void test_keys() {
  uint64_t k = 0;
  const auto key = [&](const char* s) { return help::parseKey(s, strlen(s), k); };
  TEST_ASSERT_TRUE(key("0123456789abcdef"));
  TEST_ASSERT_TRUE(k == 0x0123456789abcdefULL);
  for (const char* bad : {"", "0123456789abcde", "0123456789abcdef0", "0123456789ABCDEF", "0123456789abcde "})
    TEST_ASSERT_FALSE(key(bad));
}

static void test_answers() {
  Answer a;
  for (const char* s : {"hour", "always", "no", "done"}) {
    TEST_ASSERT_TRUE(help::parseAnswer(s, a));
    TEST_ASSERT_EQUAL_STRING(s, help::answerName(a));
  }
  for (const char* s : {"", "waiting", "Hour", "yes"}) TEST_ASSERT_FALSE(help::parseAnswer(s, a));
}

// ---- The rules and words of the page

namespace {
struct Page : Desk {
  Situation s;
  Page() {
    s.who = visitor(ip(20), 1);
    s.seen = DeviceStore::Known::kYes;
    s.mayPause = true;
  }
  PauseState state() { return help::pauseState(desk, s, wait); }
  Reply pause(const char* on = "1") { return help::setPause(desk, s, on); }
  char name[rules::kMaxRuleDomain + 1];
  Reply ask(const char* site, const char* key = "00000000000000a1") {
    return help::ask(desk, s, site, strlen(site), key, strlen(key), name);
  }
  std::string json(const char* key = "00000000000000a1") {
    Out o;
    Request room[HelpDesk::kShown];
    TEST_ASSERT_TRUE(help::writeState(o, desk, s, key, strlen(key), room));
    return o.s;
  }
  void expect(PauseState st, int code, const char* text) {
    same(st, state());
    const Reply r = pause();
    TEST_ASSERT_EQUAL(code, r.code);
    TEST_ASSERT_EQUAL_STRING(text, r.text);
  }
};
}  // namespace

static void test_when_a_device_may_pause() {
  Page p;
  p.s.mayPause = false;
  p.expect(PauseState::kDenied, 403, "This device can't pause ad blocking. Ask the owner.");
  p.s.seen = DeviceStore::Known::kNotYet;
  p.expect(PauseState::kNew, 409, "The blocker doesn't know this device yet. Try again in a moment.");
  p.s.seen = DeviceStore::Known::kUnseen;
  p.expect(PauseState::kUnseen, 409, "This device doesn't use the blocker directly, so it can't pause it.");
  p.s.everyone = true;
  p.expect(PauseState::kEveryone, 200, "Ad blocking is already paused for everyone.");
  p.s.noList = true;
  p.expect(PauseState::kNoList, 409, "No block list is loaded, so there is nothing to pause.");
  p.s.closed = true;
  p.expect(PauseState::kClosed, 403, "No internet for this device now.");
  strcpy(p.s.until, "Mon 07:00");
  p.expect(PauseState::kClosed, 403, "No internet for this device until Mon 07:00.");
  TEST_ASSERT_EQUAL_STRING(
      "{\"ip\":\"192.168.1.20\",\"pause\":\"closed\",\"until\":\"Mon 07:00\",\"asks\":[]}", p.json().c_str());
  p.s.banned = true;
  p.expect(PauseState::kBanned, 403, "The owner has blocked this device.");
  TEST_ASSERT_FALSE(p.desk.anyPaused());
  p.s = Page().s;
  p.expect(PauseState::kReady, 200, "Ad blocking is paused for this device for 5 minutes.");
  p.expect(PauseState::kOn, 200, "Ad blocking is already paused.");
  TEST_ASSERT_EQUAL(400, p.pause("").code);
  TEST_ASSERT_EQUAL_STRING("Ad blocking is on again.", p.pause("0").text);
  TEST_ASSERT_EQUAL(200, p.pause("0").code);
  TEST_ASSERT_EQUAL_STRING("There was no pause for this device.", p.pause("0").text);  // ended already
  p.pause();
  p.clock.advanceMs(5 * kMin);
  TEST_ASSERT_EQUAL_STRING("There was no pause for this device.", p.pause("0").text);  // over
  p.desk.setOn(false), p.desk.setOn(true);
  p.pause(), p.pause("0");
  same(PauseState::kReady, p.state());
  for (int i = 0; i < 3; i++) p.pause(), p.pause("0");
  p.expect(PauseState::kUsed, 429, "You have paused 4 times in an hour. Try again in 60 minutes.");
  TEST_ASSERT_EQUAL_UINT32(3600, p.pause().retryS);
  p.desk.setOn(false);
  TEST_ASSERT_EQUAL(403, p.pause().code);
  TEST_ASSERT_EQUAL_STRING(help::kOffText, p.pause("0").text);
}

// Guests or the internet can arrive with the router's address, and it may ask for the whole home.
static void test_the_routers_address_gets_nothing() {
  Page p;
  p.s.router = true;
  p.expect(PauseState::kRouter, 403,
           "This page can't tell which device you use. Please tell the owner yourself.");
  TEST_ASSERT_EQUAL(403, p.ask("shop.example").code);
  TEST_ASSERT_FALSE(p.desk.anyPaused());
  TEST_ASSERT_EQUAL(0, p.desk.waiting());
}

static void test_looking_at_the_page_changes_nothing() {
  Page p;
  for (unsigned i = 1; i <= 200; i++) {
    p.s.who = visitor(ip(i));
    TEST_ASSERT_TRUE(p.json().find("\"ready\"") != std::string::npos);
  }
  for (unsigned i = 1; i <= 200; i++) {  // nor does a refusal
    p.s.who = visitor(ip(i));
    p.s.mayPause = false;
    TEST_ASSERT_EQUAL(403, p.pause().code);
    TEST_ASSERT_EQUAL(400, p.ask("nonsense").code);
  }
  for (unsigned i = 1; i <= 16; i++) same(PauseResult::kOk, p.Desk::pause(visitor(ip(i, 7))));
}

static void test_asking() {
  Page p;
  p.s.mayPause = false;  // neither matters
  p.s.seen = DeviceStore::Known::kUnseen;
  TEST_ASSERT_EQUAL(400, p.ask("shop.example", "x").code);
  TEST_ASSERT_EQUAL(400, p.ask("shop").code);
  TEST_ASSERT_EQUAL_STRING("", p.name);
  TEST_ASSERT_EQUAL(200, p.ask("https://shop.example/cart").code);
  TEST_ASSERT_EQUAL_STRING("shop.example", p.name);
  TEST_ASSERT_EQUAL_STRING(
      "{\"ip\":\"192.168.1.20\",\"pause\":\"unseen\",\"asks\":[{\"name\":\"shop.example\",\"state\":"
      "\"waiting\"}]}",
      p.json().c_str());
  TEST_ASSERT_EQUAL_STRING("{\"ip\":\"192.168.1.20\",\"pause\":\"unseen\",\"asks\":[]}", p.json("").c_str());
  for (const char* key : {"00000000000000b2", "a1", "00000000000000A1", "00000000000000a1 "})
    TEST_ASSERT_TRUE(p.json(key).find("shop") == std::string::npos);  // somebody else, or no key
  // Somebody's page made the key 0: no key isn't that one.
  p.ask("zero.example", "0000000000000000");
  TEST_ASSERT_TRUE(p.json("0000000000000000").find("zero") != std::string::npos);
  TEST_ASSERT_TRUE(p.json("").find("zero") == std::string::npos);
  TEST_ASSERT_TRUE(p.json("000000000000000g").find("zero") == std::string::npos);
  p.desk.answer(p.all()[0].id, Answer::kHour);
  TEST_ASSERT_TRUE(p.json().find("\"state\":\"hour\",\"left\":3600}") != std::string::npos);
  p.ask("b.example"), p.ask("c.example");
  TEST_ASSERT_EQUAL(409, p.ask("d.example").code);
  TEST_ASSERT_EQUAL_STRING("", p.name);
  p.s.closed = true;
  TEST_ASSERT_EQUAL(403, p.ask("e.example").code);
  p.desk.setOn(false);
  TEST_ASSERT_EQUAL_STRING(help::kOffText, p.ask("e.example").text);
}

// ---- What the owner's answer may open

namespace {
diag::WhyVerdict verdict(diag::QueryOutcome o, diag::WhyLayer l) {
  diag::WhyVerdict v;
  v.outcome = o;
  v.layer = l;
  strcpy(v.profile, "Kids");
  return v;
}
}  // namespace

static void test_a_rule_only_for_what_the_list_blocks() {
  using diag::QueryOutcome;
  using diag::WhyLayer;
  const rules::RuleList none(HeapMemory::get());
  const auto may = [&](QueryOutcome o, WhyLayer l) {
    return help::mayAllow("shop.example", verdict(o, l), &none).code;
  };
  TEST_ASSERT_EQUAL(507, help::mayAllow("shop.example", verdict(QueryOutcome::kBlocked, WhyLayer::kBlocklist),
                                        nullptr)
                             .code);  // nobody knows what it would open
  TEST_ASSERT_EQUAL(200, may(QueryOutcome::kBlocked, WhyLayer::kBlocklist));
  for (int l = 0; l < diag::kWhyLayers; l++) {
    if (static_cast<WhyLayer>(l) == WhyLayer::kBlocklist) continue;
    for (const QueryOutcome o : {QueryOutcome::kBlocked, QueryOutcome::kForwarded, QueryOutcome::kRewritten,
                                 QueryOutcome::kLocal, QueryOutcome::kBanned})
      TEST_ASSERT_EQUAL(409, may(o, static_cast<WhyLayer>(l)));
  }
  TEST_ASSERT_EQUAL(409, may(QueryOutcome::kForwarded, WhyLayer::kBlocklist));
  TEST_ASSERT_EQUAL_STRING(
      "You blocked this yourself. Change it under Blocking.",
      help::mayAllow("shop.example", verdict(QueryOutcome::kBlocked, WhyLayer::kBlockRule), &none).text);
}

static void test_a_rule_never_opens_the_owners_own_rules() {
  const diag::WhyVerdict v = verdict(diag::QueryOutcome::kBlocked, diag::WhyLayer::kBlocklist);
  const auto with = [&](const char* own) {
    rules::RuleList l(HeapMemory::get());
    TEST_ASSERT_TRUE(l.add({"first.example", 13}) && l.add({own, strlen(own)}));
    return help::mayAllow("shop.example", v, &l).code;
  };
  TEST_ASSERT_EQUAL(409, with("casino.shop.example"));
  TEST_ASSERT_EQUAL(409, with("a.b.shop.example"));
  TEST_ASSERT_EQUAL(409, with("shop.example"));  // whatever the verdict says
  TEST_ASSERT_EQUAL(409, with("example"));
  TEST_ASSERT_EQUAL(409, with("casino*.shop.example"));
  TEST_ASSERT_EQUAL(409, with("sh*"));
  const auto words = [&](const char* own) {
    rules::RuleList l(HeapMemory::get());
    TEST_ASSERT_TRUE(l.add({own, strlen(own)}));
    return std::string(help::mayAllow("shop.example", v, &l).text);
  };  // a pattern longer than the name can still be for the name itself
  TEST_ASSERT_EQUAL_STRING("You blocked this yourself. Change it under Blocking.",
                           words("s*h*o*p*.example").c_str());
  TEST_ASSERT_EQUAL_STRING("You blocked something below", words("ads*.shop.example").substr(0, 27).c_str());
  TEST_ASSERT_EQUAL(200, with("*casino*"));
  TEST_ASSERT_EQUAL(200, with("workshop.example"));
  TEST_ASSERT_EQUAL(200, with("shop.example.org"));
  TEST_ASSERT_EQUAL(200, with("p.example"));
}

static void test_what_the_owner_sees() {
  using diag::QueryOutcome;
  using diag::WhyLayer;
  Page p;
  p.ask("shop.example");
  const auto line = [&](const diag::WhyVerdict& v) {
    Out o;
    util::CompactJson<Out> j(o, 64);
    help::writeRequest(j, p.all()[0], v);
    TEST_ASSERT_TRUE(j.ok());
    return o.s;
  };
  TEST_ASSERT_EQUAL_STRING(
      "{\"id\":1,\"name\":\"shop.example\",\"ip\":\"192.168.1.20\",\"mac\":\"00:00:00:00:00:01\",\"ago\":0,"
      "\"state\":\"waiting\",\"outcome\":\"blocked\",\"by\":\"blocklist\"}",
      line(verdict(QueryOutcome::kBlocked, WhyLayer::kBlocklist)).c_str());
  TEST_ASSERT_TRUE(line(verdict(QueryOutcome::kBlocked, WhyLayer::kService))
                       .find("\"by\":\"service\",\"limited\":true}") != std::string::npos);
  // Only redirected: not a limit that blocks.
  TEST_ASSERT_FALSE(help::isLimited(verdict(QueryOutcome::kRewritten, WhyLayer::kSafeSearch)));
}

void runServiceTests();  // service_tests.cpp

int main(int, char**) {
  UNITY_BEGIN();
  RUN_TEST(test_a_pause_holds_for_one_device_and_five_minutes);
  RUN_TEST(test_four_pauses_an_hour);
  RUN_TEST(test_another_identity_starts_no_new_count);
  RUN_TEST(test_a_repeater_with_one_mac_has_several_devices);
  RUN_TEST(test_a_flood_of_addresses_leaves_room_for_known_devices);
  RUN_TEST(test_asking_uses_up_no_places_for_pausing);
  RUN_TEST(test_switching_off_ends_everything);
  RUN_TEST(test_a_request_and_its_answer);
  RUN_TEST(test_only_the_browser_that_asked_sees_it);
  RUN_TEST(test_limits_for_one_device);
  RUN_TEST(test_asking_again_after_an_answer_replaces_it);
  RUN_TEST(test_a_flood_pushes_out_nothing_that_waits);
  RUN_TEST(test_clearing_also_frees_the_places_of_unknown_devices);
  RUN_TEST(test_a_pause_keeps_its_place_after_clearing);
  RUN_TEST(test_open_requests_are_forgotten);
  RUN_TEST(test_random_use);
  RUN_TEST(test_dns_tasks_ask_while_pages_change_things);
  RUN_TEST(test_sites);
  RUN_TEST(test_keys);
  RUN_TEST(test_answers);
  RUN_TEST(test_when_a_device_may_pause);
  RUN_TEST(test_the_routers_address_gets_nothing);
  RUN_TEST(test_looking_at_the_page_changes_nothing);
  RUN_TEST(test_asking);
  RUN_TEST(test_a_rule_only_for_what_the_list_blocks);
  RUN_TEST(test_a_rule_never_opens_the_owners_own_rules);
  RUN_TEST(test_what_the_owner_sees);
  runServiceTests();
  return UNITY_END();
}
