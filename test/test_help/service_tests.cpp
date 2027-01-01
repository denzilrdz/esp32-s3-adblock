// Tests for lib/core/help/help_service: the page and the owner's answers together with the real
// devices, profiles, custom rules and matcher, as src/web/dashboard_help.cpp puts them together.

#include <unity.h>

#include <cstring>
#include <map>
#include <memory>
#include <string>
#include <vector>

#include "blocklist/index.h"
#include "blocklist/matcher.h"
#include "clients/device_finder.h"
#include "clients/device_store.h"
#include "fakes/capturing_logger.h"
#include "fakes/fake_clock.h"
#include "fakes/fake_random.h"
#include "fakes/heap_memory.h"
#include "fakes/mem_file_system.h"
#include "family/profile_store.h"
#include "help/help_service.h"
#include "help/list_pause.h"
#include "rules/rule_store.h"

using clients::DeviceStore;
using help::Answer;
using help::Reply;
using help::Request;
using help::Situation;
using rules::RuleStatus;

namespace {

constexpr const char* kKey = "00000000000000a1";

struct NoLock final : hal::ILock {
  void lock() override {}
  void unlock() override {}
};

struct Arp final : hal::IArpTable {
  bool macOf(uint32_t address, uint8_t (&mac)[6]) override {
    const auto it = table.find(address);
    if (it == table.end()) return false;
    const uint8_t m[6] = {2, 0, 0, 0, 0, it->second};
    memcpy(mac, m, 6);
    return true;
  }
  std::map<uint32_t, uint8_t> table;
};

struct ListedNames final : blocklist::IIndex {
  blocklist::DomainSet set{HeapMemory::get()};
  bool contains(uint64_t h) const override { return set.contains(h); }
  uint32_t count() const override { return static_cast<uint32_t>(set.size()); }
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

uint32_t ip(unsigned last) {
  const uint8_t bytes[4] = {192, 168, 1, static_cast<uint8_t>(last)};
  uint32_t v;
  memcpy(&v, bytes, 4);
  return v;
}

// The whole blocker without network and web server. The list blocks shop.example, casino.example and
// everything below ads.example.
struct House final : diag::IWhySources, help::IOwnRules {
  MemFileSystem fs;
  NoLock lock;
  Arp arp;
  CapturingLogger log;
  FakeClock clock;
  blocklist::IndexHolder index;
  blocklist::Matcher matcher{index};
  rules::RuleStore store{fs, {}, HeapMemory::get(), matcher, lock, log, clock};
  family::ProfileStore profiles{fs, {}, HeapMemory::get(), lock, log, clock};
  DeviceStore devices{fs, {}, HeapMemory::get(), lock, arp, log, clock};
  help::HelpDesk desk{clock, lock};
  dns::LocalZoneOptions zones;
  bool everyonePaused = false;
  dns::AnswerChecks checks{false, false};
  std::vector<uint8_t> cached;  // what the cache has for every name
  int looks = 0;                // into the cache
  int storageCode = 200;
  int allowed = 0;  // how often allow() was asked
  std::string said;
  help::Blocker b{devices, profiles, *this, zones, ip(1), true, true};
  uint8_t kids = 0;

  explicit House(const char* ownBlocks = "", bool loadRules = true) {
    clock.setSynced(true);
    clock.setLocal(2026, 1, 2, 12, 0);  // a Friday
    std::unique_ptr<ListedNames> list(new ListedNames());
    for (const char* n : {"shop.example", "casino.example", "ads.example"}) list->set.add(n, strlen(n));
    list->set.finalize();
    index.publish(std::move(list));
    if (ownBlocks[0]) put("/custom.txt", ownBlocks);
    store.begin(loadRules);
    profiles.begin();
    devices.begin(nullptr, &profiles);
    desk.setOn(true);
  }
  void put(const char* path, const std::string& text) {
    fs.put(path, MemFileSystem::Bytes(text.begin(), text.end()));
  }
  // One lookup by the device with this MAC.
  uint32_t lookup(unsigned at, uint8_t mac) {
    arp.table[ip(at)] = mac;
    devices.checkBanned(ip(at));
    return ip(at);
  }
  static clients::DeviceKey key(uint32_t address) {
    clients::DeviceKey k;
    k.ip = address;
    return k;
  }
  void name(uint32_t address, const char* n) {
    const clients::DeviceType type = clients::DeviceType::kNone;
    TEST_ASSERT_TRUE(devices.setName(key(address), n, strlen(n), &type) == clients::DeviceStatus::kOk);
  }
  family::Profile kidsProfile() const {
    family::Profile p;
    p.id = kids;
    p.setName("Kids", 4);
    return p;
  }
  void save(const family::Profile& p) {
    TEST_ASSERT_TRUE(profiles.put(p, kids) == family::Status::kOk);
    profiles.tick();
  }
  void makeKid(uint32_t address) {
    if (!kids) save(kidsProfile());
    clients::DeviceKey k;
    TEST_ASSERT_TRUE(devices.identify(key(address), k) == clients::DeviceStatus::kOk);
    TEST_ASSERT_TRUE(profiles.assign(kids, k) == family::Status::kOk);
  }

  // diag::IWhySources, as app::WhySources.
  bool whyBanned(uint32_t c) override { return devices.isBanned(c); }
  dns::FamilyStep whyFamily(const dns::Query& q, uint32_t c, dns::RewriteAnswer& rw,
                            family::Explained& e) override {
    const uint8_t p = devices.profileOf(c);
    return p ? profiles.explain(p, q, rw, e) : dns::FamilyStep::kNone;
  }
  bool whyRewrite(const dns::Query&, dns::RewriteAnswer&, char (&)[diag::kWhyRuleText]) override {
    return false;
  }
  bool whyBlockingOn() override { return !everyonePaused; }
  uint32_t whyListPaused(uint32_t c) override {
    return help::listPaused(desk, devices, profiles, c, devices.profileOf(c));
  }
  bool whyRulesOff() override { return store.problems().skipped; }
  bool whyProfilesIncomplete() override { return profiles.incomplete(); }
  bool whyBansIncomplete() override { return devices.bansIncomplete(); }
  dns::AnswerChecks whyChecks() override { return checks; }
  const uint8_t* whyAnswer(const dns::Query&, size_t& len) override {
    looks++;
    len = cached.size();
    return len ? cached.data() : nullptr;
  }
  diag::WhyMatch whyListed(const char* name, size_t len, blocklist::MatchTrace& t) override {
    return store.explain(name, len, t);
  }

  // help::IOwnRules, as the dashboard.
  int storage() override { return storageCode; }
  int completeBlocks(rules::RuleListPtr& out) override {
    out = store.complete(false);
    said = out ? "" : "can't be read";
    return out ? 200 : 507;
  }
  int allow(const char* n, uint32_t seconds, uint32_t) override {
    allowed++;
    bool thisRunOnly;
    const rules::Rule r{n, strlen(n)};
    const RuleStatus st = seconds ? store.addTimed(r, seconds, thisRunOnly) : store.add(true, r);
    said = st == RuleStatus::kOk ? "allowed" : "not saved";
    return st == RuleStatus::kOk ? 200 : 507;
  }

  Reply ask(uint32_t from, const char* site, const char* k = kKey) {
    return help::askFrom(desk, b, from, site, strlen(site), k, strlen(k));
  }
  std::vector<Request> all() {
    std::vector<Request> out;
    Request r;
    for (uint32_t at = 0; desk.next(at, r);) out.push_back(r);
    return out;
  }
  Reply answer(const char* site, const char* how) {
    std::string id = "0";
    for (const Request& r : all())
      if (!strcmp(r.name, site)) id = std::to_string(r.id);
    return help::answerRequest(&desk, b, *this, id.c_str(), site, how);
  }
  bool blocks(const char* n) { return matcher.blocks(n, strlen(n), false); }
  std::string pauseOf(uint32_t from) {
    uint32_t left;
    return help::pauseStateName(help::pauseState(desk, help::situationOf(b, from), left));
  }
  std::string json() {
    Out o;
    TEST_ASSERT_TRUE(help::writeRequests(o, &desk, true, b));
    return o.s;
  }
};

// ---- What the owner's answer may open

// The reviewer's case: the last start crashed, so the rules are on flash and off. The allow rule would
// bring them back with itself on top, and open what the owner has blocked.
void test_rules_that_are_off_after_a_crash_are_not_gone_over() {
  for (const char* how : {"hour", "always"})
    for (const char* own : {"casino.example\n", "example.org\nwww.casino.example\n"}) {
      House h(own, false);
      TEST_ASSERT_TRUE(h.store.problems().skipped);
      const uint32_t phone = h.lookup(20, 1);
      TEST_ASSERT_EQUAL(200, h.ask(phone, "casino.example").code);
      TEST_ASSERT_EQUAL(409, h.answer("casino.example", how).code);
      TEST_ASSERT_EQUAL(0, h.allowed);
      TEST_ASSERT_TRUE(h.blocks("www.casino.example"));
      TEST_ASSERT_EQUAL(1, h.desk.waiting());
    }
  // Others can be opened, and the rules are back.
  House h("casino.example\n", false);
  h.ask(h.lookup(20, 1), "shop.example");
  TEST_ASSERT_EQUAL(200, h.answer("shop.example", "hour").code);
  TEST_ASSERT_FALSE(h.blocks("shop.example"));
  TEST_ASSERT_TRUE(h.blocks("casino.example"));
}

void test_no_rule_while_the_own_ones_cannot_be_read() {
  for (const bool loaded : {true, false})
    for (const char* how : {"hour", "always"}) {
      House h;
      h.put("/custom.txt", "casino.example\nother.example\n");
      h.fs.failReadPath = "/custom.txt";
      if (loaded) h.store.begin(true);
      if (!loaded) h.store.begin(false);
      h.ask(h.lookup(20, 1), "casino.example");
      const Reply r = h.answer("casino.example", how);
      TEST_ASSERT_EQUAL(507, r.code);
      TEST_ASSERT_EQUAL_STRING("", r.text);
      TEST_ASSERT_EQUAL_STRING("can't be read", h.said.c_str());
      TEST_ASSERT_EQUAL(0, h.allowed);
      TEST_ASSERT_EQUAL(1, h.desk.waiting());
      TEST_ASSERT_EQUAL(200, h.answer("casino.example", "no").code);  // needs no rules
    }
}

void test_an_answer() {
  House h;
  const uint32_t phone = h.lookup(20, 1);
  h.ask(phone, "shop.example");
  h.ask(phone, "www.ads.example");
  TEST_ASSERT_EQUAL(400, h.answer("shop.example", "maybe").code);
  TEST_ASSERT_EQUAL(404, help::answerRequest(&h.desk, h.b, h, "7", "shop.example", "no").code);
  // An id from before a restart, now that of another site.
  TEST_ASSERT_EQUAL(404, help::answerRequest(&h.desk, h.b, h, "1", "casino.example", "always").code);
  TEST_ASSERT_EQUAL(404, help::answerRequest(nullptr, h.b, h, "1", "shop.example", "no").code);
  h.storageCode = 507;
  TEST_ASSERT_EQUAL(507, h.answer("shop.example", "always").code);
  TEST_ASSERT_EQUAL(507,
                    help::answerRequest(&h.desk, h.b, h, "9", "x.example", "hour").code);  // first of all
  TEST_ASSERT_EQUAL(0, h.allowed);
  TEST_ASSERT_EQUAL(2, h.desk.waiting());
  h.storageCode = 200;
  Reply r = h.answer("shop.example", "hour");
  TEST_ASSERT_EQUAL(200, r.code);
  TEST_ASSERT_EQUAL_STRING("", r.text);  // the rule has the words
  TEST_ASSERT_FALSE(h.blocks("shop.example"));
  TEST_ASSERT_EQUAL(0, h.store.list(true)->count());                // a timed one
  TEST_ASSERT_EQUAL(409, h.answer("shop.example", "always").code);  // once
  TEST_ASSERT_EQUAL(200, h.answer("www.ads.example", "always").code);
  TEST_ASSERT_TRUE(h.store.list(true)->contains({"www.ads.example", 15}));
  TEST_ASSERT_TRUE(h.blocks("ads.example"));
  h.clock.advanceSeconds(3600);
  h.store.tickTimed();
  TEST_ASSERT_TRUE(h.blocks("shop.example"));
  h.ask(phone, "casino.example");
  r = h.answer("casino.example", "done");
  TEST_ASSERT_EQUAL_STRING("answered", r.text);
  TEST_ASSERT_TRUE(h.blocks("casino.example"));
}

void test_a_rule_that_is_not_saved_leaves_the_request() {
  for (const char* how : {"hour", "always"}) {
    House h;
    h.ask(h.lookup(20, 1), "shop.example");
    h.fs.failOpenWrite = true;
    TEST_ASSERT_EQUAL(507, h.answer("shop.example", how).code);
    TEST_ASSERT_EQUAL_STRING("not saved", h.said.c_str());
    TEST_ASSERT_EQUAL(1, h.desk.waiting());
    TEST_ASSERT_TRUE(h.blocks("shop.example"));
  }
}

// Blocked for where it leads, but that answer has left the cache: nobody can say so now.
void test_a_name_whose_answer_is_gone_can_be_asked_for_and_opened() {
  for (const char* how : {"hour", "always"}) {
    House h;
    h.checks.cname = true;
    const uint32_t phone = h.lookup(20, 1);
    TEST_ASSERT_EQUAL_STRING("Asked. The answer appears here.", h.ask(phone, "metrics.example").text);
    TEST_ASSERT_EQUAL(200, h.answer("metrics.example", how).code);
    TEST_ASSERT_EQUAL(1, h.allowed);
  }
  House own("x.metrics.example\n");  // never over a rule of the owner's
  own.checks.cname = true;
  own.ask(own.lookup(20, 1), "metrics.example");
  TEST_ASSERT_EQUAL(409, own.answer("metrics.example", "always").code);
  TEST_ASSERT_EQUAL(0, own.allowed);
  // While "1 hour" runs: "always", but not another hour.
  House timed;
  timed.checks.cname = true;
  const uint32_t phone = timed.lookup(20, 1);
  timed.ask(phone, "metrics.example");
  TEST_ASSERT_EQUAL(200, timed.answer("metrics.example", "hour").code);
  timed.ask(phone, "metrics.example");
  TEST_ASSERT_EQUAL(409, timed.answer("metrics.example", "hour").code);
  TEST_ASSERT_EQUAL(200, timed.answer("metrics.example", "always").code);
}

// The rule would also open an address of the home, and nobody can see whether there is one.
void test_no_rule_for_good_without_an_answer_while_the_home_is_guarded() {
  const char* const text =
      "The blocker can't see right now where this site leads. Allow it for 1 hour, or let the person open "
      "it again and answer then.";
  for (const bool cname : {true, false}) {
    House h;
    h.checks = {cname, true};
    const uint32_t phone = h.lookup(20, 1);
    h.ask(phone, "metrics.example");
    Reply r = h.answer("metrics.example", "always");
    TEST_ASSERT_EQUAL(409, r.code);
    TEST_ASSERT_EQUAL_STRING(text, r.text);
    TEST_ASSERT_EQUAL(0, h.allowed);
    TEST_ASSERT_EQUAL(1, h.desk.waiting());
    TEST_ASSERT_EQUAL(200, h.answer("metrics.example", "hour").code);
    h.ask(phone, "metrics.example");  // while the hour runs
    r = h.answer("metrics.example", "always");
    TEST_ASSERT_EQUAL(409, r.code);
    TEST_ASSERT_EQUAL_STRING(text, r.text);
    r = h.answer("metrics.example", "hour");
    TEST_ASSERT_EQUAL(409, r.code);  // and doesn't advise what is refused
    TEST_ASSERT_EQUAL_STRING("This site is open for 60 more minutes. Answer when they are over.", r.text);
    TEST_ASSERT_EQUAL(1, h.allowed);
  }
  // A name on the list, as before; but not while an hour shows that nothing is known.
  House listed;
  listed.checks.rebind = true;
  const uint32_t phone = listed.lookup(20, 1);
  listed.ask(phone, "casino.example");
  TEST_ASSERT_EQUAL(200, listed.answer("casino.example", "always").code);
  listed.ask(phone, "shop.example");
  TEST_ASSERT_EQUAL(200, listed.answer("shop.example", "hour").code);
  listed.ask(phone, "shop.example");
  TEST_ASSERT_EQUAL(409, listed.answer("shop.example", "always").code);
  listed.cached = std::vector<uint8_t>(12, 0);  // looked up again: it doesn't point into the home
  TEST_ASSERT_EQUAL(200, listed.answer("shop.example", "always").code);
}

// So that the page offers what the answer above accepts.
void test_the_list_says_when_nobody_knows_where_a_name_leads() {
  const char* const unknown = "\"outcome\":\"forwarded\",\"by\":\"none\",\"noAnswer\":true}";
  House h;
  h.checks.cname = true;
  const uint32_t phone = h.lookup(20, 1);
  h.ask(phone, "shop.example");  // on the list itself: where it leads doesn't matter
  h.ask(phone, "metrics.example");
  const std::string s = h.json();
  TEST_ASSERT_TRUE_MESSAGE(s.find(unknown) != std::string::npos, s.c_str());
  TEST_ASSERT_TRUE(s.find("\"by\":\"blocklist\"}") != std::string::npos);
  h.cached = std::vector<uint8_t>(12, 0);  // an answer that leads nowhere
  TEST_ASSERT_TRUE(h.json().find("noAnswer") == std::string::npos);
  h.cached.clear();
  h.checks.cname = false;  // nobody would look at the answer
  TEST_ASSERT_TRUE(h.json().find("noAnswer") == std::string::npos);
  // A full list: a few looks into the cache for each request, and nothing else.
  House full;
  full.checks.cname = true;
  for (unsigned i = 0; i < help::HelpDesk::kMaxRequests; i++) {
    const uint32_t at = full.lookup(20 + i, static_cast<uint8_t>(1 + i));
    full.name(at, ("Device " + std::to_string(i)).c_str());
    TEST_ASSERT_EQUAL(200, full.ask(at, ("m" + std::to_string(i) + ".example").c_str()).code);
  }
  full.looks = 0;
  const std::string all = full.json();
  size_t found = 0;
  for (size_t p = 0; (p = all.find(unknown, p)) != std::string::npos; p++) found++;
  TEST_ASSERT_EQUAL(help::HelpDesk::kMaxRequests, found);
  TEST_ASSERT_EQUAL(6 * help::HelpDesk::kMaxRequests,
                    full.looks);  // A, AAAA and HTTPS, each with and without DO
}

// The device has paused the list, or its internet is off: what the owner sees and may do is what
// holds after that.
void test_a_pause_changes_neither_what_the_owner_sees_nor_may() {
  const char* const blocked = "\"outcome\":\"blocked\",\"by\":\"blocklist\"}";
  for (int what = 0; what < 4; what++) {
    House h;
    const uint32_t phone = h.lookup(20, 1);
    h.name(phone, "Phone");
    if (what == 2) h.makeKid(phone);
    TEST_ASSERT_EQUAL_STRING("Asked. The answer appears here.", h.ask(phone, "shop.example").text);
    TEST_ASSERT_EQUAL_STRING(help::kAskedNotBlocked, h.ask(phone, "open.example").text);
    if (what == 0) help::setPause(h.desk, help::situationOf(h.b, phone), "1");
    if (what == 1) h.everyonePaused = true;
    if (what == 2) {
      TEST_ASSERT_TRUE(h.profiles.pause(h.kids, 60) == family::Status::kOk);
      h.profiles.tick();
    }
    bool banned;
    if (what == 3) h.devices.toggleBan(House::key(phone), banned);
    diag::WhyReport now;
    TEST_ASSERT_TRUE(diag::explain(h, "shop.example", phone, h.zones, now));
    TEST_ASSERT_TRUE(now.now.layer != diag::WhyLayer::kBlocklist);  // the pause is on
    TEST_ASSERT_TRUE_MESSAGE(h.json().find(blocked) != std::string::npos, h.json().c_str());
    TEST_ASSERT_TRUE(h.json().find("\"outcome\":\"forwarded\",\"by\":\"none\"") != std::string::npos);
    TEST_ASSERT_EQUAL(409, h.answer("open.example", "always").code);
    TEST_ASSERT_EQUAL(200, h.answer("shop.example", "always").code);
  }
}

void test_limits_of_the_profile_are_the_devices_own() {
  House h;
  const uint32_t tablet = h.lookup(20, 1), phone = h.lookup(21, 2);
  family::Profile p = h.kidsProfile();
  p.addRule(false, "shop.example", 12);
  h.save(p);
  h.makeKid(tablet);
  h.ask(tablet, "shop.example");
  TEST_ASSERT_TRUE(h.json().find("\"by\":\"profile_block\",\"limited\":true") != std::string::npos);
  TEST_ASSERT_EQUAL_STRING("The limits of Kids block it. Change them, then answer: try again.",
                           h.answer("shop.example", "always").text);
  TEST_ASSERT_EQUAL(200, h.answer("shop.example", "no").code);
  h.ask(phone, "shop.example");
  TEST_ASSERT_EQUAL(200, h.answer("shop.example", "hour").code);
}

void test_the_list_for_the_owner() {
  House h;
  const uint32_t phone = h.lookup(20, 1);
  h.ask(phone, "shop.example");
  help::setPause(h.desk, help::situationOf(h.b, phone), "1");
  TEST_ASSERT_EQUAL_STRING(
      "{\"on\":true,\"max\":16,\"asks\":[{\"id\":1,\"name\":\"shop.example\",\"ip\":\"192.168.1.20\","
      "\"mac\":\"02:00:00:00:00:01\",\"ago\":0,\"state\":\"waiting\",\"outcome\":\"blocked\",\"by\":"
      "\"blocklist\"}],\"paused\":[{\"ip\":\"192.168.1.20\",\"mac\":\"02:00:00:00:00:01\",\"left\":300}]}",
      h.json().c_str());
  h.clock.advanceMs(DeviceStore::kRecheckMs);
  h.arp.table.clear();
  h.lookup(33, 1);  // the phone has a new address
  const std::string moved = h.json();
  TEST_ASSERT_TRUE(moved.find("1.20") == std::string::npos && moved.find("1.33") != std::string::npos);
  Out o;
  TEST_ASSERT_TRUE(help::writeRequests(o, nullptr, false, h.b));
  TEST_ASSERT_EQUAL_STRING("{\"on\":false,\"max\":16,\"asks\":[],\"paused\":[]}", o.s.c_str());
}

// "1 hour" was the answer, and now it shall be for good.
void test_always_while_the_hour_runs() {
  House h;
  const uint32_t phone = h.lookup(20, 1);
  h.ask(phone, "shop.example");
  TEST_ASSERT_EQUAL(200, h.answer("shop.example", "hour").code);
  h.clock.advanceSeconds(3600 - 12 * 60);
  TEST_ASSERT_EQUAL_STRING("Asked. The site is open for 12 more minutes.", h.ask(phone, "shop.example").text);
  TEST_ASSERT_EQUAL_STRING("Asked. The site is open for 12 more minutes.",
                           h.ask(h.lookup(21, 2), "www.shop.example", "00000000000000b2").text);
  const Reply hour = h.answer("shop.example", "hour");
  TEST_ASSERT_EQUAL(409, hour.code);
  TEST_ASSERT_EQUAL_STRING(
      "This site is open for 12 more minutes. Always allow it, or answer when they are over.", hour.text);
  TEST_ASSERT_EQUAL(200, h.answer("shop.example", "always").code);
  TEST_ASSERT_TRUE(h.store.list(true)->contains({"shop.example", 12}));
  h.clock.advanceSeconds(3600);
  h.store.tickTimed();
  TEST_ASSERT_FALSE(h.blocks("shop.example"));
  h.ask(phone, "casino.example");
  h.answer("casino.example", "hour");
  h.clock.advanceSeconds(3541);
  TEST_ASSERT_EQUAL_STRING("Asked. The site is open for 1 more minute.", h.ask(phone, "casino.example").text);
}

// An hour that the owner gave on the dashboard says nothing about for good.
void test_always_while_the_hour_runs_keeps_the_own_rules() {
  for (const char* own : {"casino.example\n", "www.casino.example\n"}) {
    House h(own);
    bool thisRunOnly;
    TEST_ASSERT_TRUE(h.store.addTimed({"casino.example", 14}, 3600, thisRunOnly) == RuleStatus::kOk);
    h.ask(h.lookup(20, 1), "casino.example");
    const Reply r = h.answer("casino.example", "always");
    TEST_ASSERT_EQUAL(409, r.code);
    TEST_ASSERT_EQUAL(0, strncmp(r.text, "You blocked ", 12));
    TEST_ASSERT_EQUAL(0, h.allowed);
  }
  // Nor does the list block it: a rule for good would open what nobody has closed.
  House h;
  bool thisRunOnly;
  h.store.addTimed({"open.example", 12}, 3600, thisRunOnly);
  h.ask(h.lookup(20, 1), "open.example");
  TEST_ASSERT_EQUAL(409, h.answer("open.example", "always").code);
}

// One for the name and one above it: nobody sees what holds after both.
void test_two_hours_for_one_name() {
  House h;
  bool thisRunOnly;
  for (const char* n : {"www.ads.example", "ads.example"})
    TEST_ASSERT_TRUE(h.store.addTimed({n, strlen(n)}, 3600, thisRunOnly) == RuleStatus::kOk);
  h.ask(h.lookup(20, 1), "www.ads.example");
  for (const char* how : {"hour", "always"}) {
    const Reply r = h.answer("www.ads.example", how);
    TEST_ASSERT_EQUAL(409, r.code);
    TEST_ASSERT_EQUAL_STRING("This site is open for 60 more minutes. Answer when they are over.", r.text);
  }
  TEST_ASSERT_EQUAL(0, h.allowed);
}

void test_only_pauses_that_hold_are_listed() {
  House h;
  const auto paused = [&h] {
    const std::string s = h.json();
    size_t n = 0;
    for (size_t i = s.find("\"paused\""); (i = s.find("\"left\"", i + 1)) != std::string::npos;) n++;
    return n;
  };
  // Counted by its address first, then known by its MAC: one device.
  for (uint8_t i = 0; i < DeviceStore::kQuickTries; i++) {
    h.devices.checkBanned(ip(20));
    h.clock.advanceMs(DeviceStore::kRetryMs);
  }
  const uint32_t phone = ip(20);
  TEST_ASSERT_EQUAL(200, help::setPause(h.desk, help::situationOf(h.b, phone), "1").code);
  TEST_ASSERT_EQUAL(1, paused());
  h.clock.advanceMs(DeviceStore::kRecheckMs);
  h.lookup(20, 1);
  const uint32_t holds = h.whyListPaused(phone);
  TEST_ASSERT_EQUAL(holds ? 1 : 0, paused());
  TEST_ASSERT_EQUAL(200, help::setPause(h.desk, help::situationOf(h.b, phone), "1").code);
  TEST_ASSERT_TRUE(h.whyListPaused(phone) != 0);
  TEST_ASSERT_EQUAL(1, paused());
  // A profile that doesn't allow it ends it at once.
  h.makeKid(phone);
  h.devices.checkBanned(phone);
  TEST_ASSERT_EQUAL(0, h.whyListPaused(phone));
  TEST_ASSERT_EQUAL(0, paused());
}

// The owner has named the device since it asked.
void test_a_device_that_was_named_since_is_known() {
  House h;
  const uint32_t phone = h.lookup(20, 1), guest = h.lookup(21, 2);
  h.ask(phone, "shop.example");
  h.ask(guest, "shop.example", "00000000000000b2");
  h.name(phone, "Phone");
  TEST_ASSERT_EQUAL(2, help::waiting(h.desk, h.b));
  h.clock.advanceSeconds(3 * 3600);
  TEST_ASSERT_EQUAL(1, help::waiting(h.desk, h.b));  // the guest's 2 hours are over
  h.ask(guest, "shop.example", "00000000000000b2");
  const uint32_t tablet = h.lookup(22, 3);
  h.ask(tablet, "casino.example");
  h.makeKid(tablet);
  help::clear(h.desk, h.b, true);
  TEST_ASSERT_EQUAL(2, h.desk.waiting());
  // Away, or its address is somebody else's now: it stays what it was.
  h.clock.advanceMs(DeviceStore::kRecheckMs);
  h.lookup(20, 7);
  help::clear(h.desk, h.b, true);
  TEST_ASSERT_EQUAL(2, h.desk.waiting());
  help::clear(h.desk, h.b, false);
  TEST_ASSERT_EQUAL(0, h.desk.waiting());
}

// It asked before the blocker had its MAC, so nobody can say that it was this one.
void test_a_request_without_a_mac_never_becomes_a_named_devices() {
  House h;
  h.devices.checkBanned(ip(20));
  TEST_ASSERT_EQUAL_STRING("new", h.pauseOf(ip(20)).c_str());
  TEST_ASSERT_EQUAL(200, h.ask(ip(20), "shop.example").code);
  h.clock.advanceMs(DeviceStore::kRecheckMs);
  h.name(h.lookup(20, 1), "Phone");
  TEST_ASSERT_TRUE(help::situationOf(h.b, ip(20)).who.known);
  TEST_ASSERT_EQUAL(1, help::waiting(h.desk, h.b));
  help::clear(h.desk, h.b, true);
  TEST_ASSERT_EQUAL(0, h.desk.waiting());
}

// Whatever the owner does first after giving the name, and with nothing else asking meanwhile.
void test_a_name_counts_before_old_requests_go() {
  House list, answer;
  for (House* h : {&list, &answer}) {
    const uint32_t phone = h->lookup(20, 1);
    h->ask(phone, "shop.example");
    h->name(phone, "Phone");
    h->clock.advanceSeconds(3 * 3600);
  }
  TEST_ASSERT_TRUE(list.json().find("shop.example") != std::string::npos);
  TEST_ASSERT_EQUAL(200,
                    help::answerRequest(&answer.desk, answer.b, answer, "1", "shop.example", "hour").code);
}

// Also what a device has used up, with no request left that would say who it is.
void test_a_name_counts_for_what_was_used_up() {
  House h;
  const uint32_t pauses = h.lookup(20, 1), asks = h.lookup(21, 2);
  for (int i = 0; i < 4; i++) {
    TEST_ASSERT_EQUAL(200, help::setPause(h.desk, help::situationOf(h.b, pauses), "1").code);
    help::setPause(h.desk, help::situationOf(h.b, pauses), "0");
  }
  h.name(pauses, "Phone");
  help::clear(h.desk, h.b, true);
  TEST_ASSERT_EQUAL_STRING("used", h.pauseOf(pauses).c_str());

  h.name(asks, "Tablet");
  for (const char* site : {"a.example", "b.example", "c.example", "d.example", "e.example"}) {
    TEST_ASSERT_EQUAL(200, h.ask(asks, site).code);
    h.answer(site, "no");
  }
  help::clear(h.desk, h.b, false);
  TEST_ASSERT_EQUAL(429, h.ask(asks, "f.example").code);
  h.name(asks, "");
  help::clear(h.desk, h.b, true);
  TEST_ASSERT_EQUAL(200, h.ask(asks, "f.example").code);
}

// The limits are those of the device, not of its old address.
void test_an_answer_for_a_device_that_has_moved() {
  House h;
  const uint32_t tablet = h.lookup(20, 1);
  family::Profile p = h.kidsProfile();
  p.addRule(false, "shop.example", 12);
  h.save(p);
  h.makeKid(tablet);
  h.ask(tablet, "shop.example");
  h.clock.advanceMs(DeviceStore::kRecheckMs);
  h.arp.table.clear();
  h.lookup(33, 1);
  h.lookup(20, 7);  // somebody else has the old one
  TEST_ASSERT_EQUAL(409, h.answer("shop.example", "always").code);
  TEST_ASSERT_EQUAL(0, h.allowed);
}

// And the other way round.
void test_a_device_without_its_name_is_unknown() {
  House h;
  const uint32_t phone = h.lookup(20, 1);
  h.name(phone, "Phone");
  h.ask(phone, "shop.example");
  h.name(phone, "");
  help::clear(h.desk, h.b, true);
  TEST_ASSERT_EQUAL(0, h.desk.waiting());
}

// ---- What is true for the device that asks

void test_the_state_of_a_device() {
  House h;
  TEST_ASSERT_EQUAL_STRING("unseen", h.pauseOf(ip(20)).c_str());
  h.devices.checkBanned(ip(20));
  TEST_ASSERT_EQUAL_STRING("new", h.pauseOf(ip(20)).c_str());  // no MAC yet
  h.clock.advanceMs(DeviceStore::kRetryMs);
  const uint32_t phone = h.lookup(20, 1);
  TEST_ASSERT_EQUAL_STRING("ready", h.pauseOf(phone).c_str());
  h.lookup(1, 9);
  TEST_ASSERT_EQUAL_STRING("router", h.pauseOf(ip(1)).c_str());
  h.b.blockingOn = false;
  TEST_ASSERT_EQUAL_STRING("everyone", h.pauseOf(phone).c_str());
  h.b.listLoaded = false;
  TEST_ASSERT_EQUAL_STRING("nolist", h.pauseOf(phone).c_str());
  bool banned;
  h.devices.toggleBan(House::key(phone), banned);
  TEST_ASSERT_EQUAL_STRING("banned", h.pauseOf(phone).c_str());
  TEST_ASSERT_EQUAL(403, h.ask(phone, "shop.example").code);
}

void test_the_state_of_a_device_with_a_profile() {
  House h;
  const uint32_t tablet = h.lookup(20, 1);
  h.makeKid(tablet);
  TEST_ASSERT_EQUAL_STRING("denied", h.pauseOf(tablet).c_str());
  family::Profile p = h.kidsProfile();
  p.helpPause = true;
  h.save(p);
  TEST_ASSERT_EQUAL_STRING("ready", h.pauseOf(tablet).c_str());
  TEST_ASSERT_TRUE(h.profiles.pause(h.kids, 60) == family::Status::kOk);
  h.profiles.tick();
  TEST_ASSERT_EQUAL_STRING("closed", h.pauseOf(tablet).c_str());
  TEST_ASSERT_EQUAL_STRING("13:00", help::situationOf(h.b, tablet).until);
  TEST_ASSERT_EQUAL(403, h.ask(tablet, "shop.example").code);
  // The pause ends in a bedtime: the internet is back after that.
  p.addBedtime({0x7F, 12 * 60 + 30, 15 * 60});
  h.save(p);
  TEST_ASSERT_TRUE(h.profiles.pause(h.kids, 60) == family::Status::kOk);
  h.profiles.tick();
  TEST_ASSERT_EQUAL_STRING("15:00", help::situationOf(h.b, tablet).until);
  TEST_ASSERT_FALSE(help::situationOf(h.b, h.lookup(21, 2)).closed);
}

// A device may call itself anything (clients::DeviceFinder): that doesn't make it one the owner knows.
void test_a_name_that_was_found_makes_nobody_known() {
  struct Lan final : hal::ILanListener {
    void listen(bool) override {}
    void ask(const uint8_t*, size_t) override {}
  } lan;
  struct Free final : hal::ITryLock {
    bool tryLock(uint32_t) override { return true; }
    void unlock() override {}
  } fileLock;
  House h;
  FakeRandom random;
  const auto inbox = std::make_unique<clients::LanInbox>();
  clients::DeviceFinder finder(*inbox, lan, h.devices, h.fs, {}, HeapMemory::get(), h.lock, fileLock, random,
                               h.log, h.clock);
  TEST_ASSERT_TRUE(finder.begin(true));
  const uint32_t a = h.lookup(20, 1);
  uint8_t request[240 + 3 + 6] = {1, 1, 6};
  request[28] = 2;  // the MAC of `a`
  request[33] = 1;
  const uint8_t rest[] = {99, 130, 83, 99, 53, 1, 3, 12, 4, 'D', 'a', 'n', 'a'};
  memcpy(request + 236, rest, sizeof(rest));
  uint8_t* const room = inbox->dhcp.claim(sizeof(request), 0);
  TEST_ASSERT_NOT_NULL(room);
  memcpy(room, request, sizeof(request));
  inbox->dhcp.publish(sizeof(request));
  finder.tick();
  const Situation s = help::situationOf(h.b, a);
  clients::FoundView found;
  TEST_ASSERT_TRUE(finder.find(s.who.key, found));
  TEST_ASSERT_EQUAL_STRING("Dana", found.name);
  TEST_ASSERT_FALSE(s.who.known);
}

// Half of the places are for these.
void test_who_is_known_to_the_owner() {
  House h;
  const uint32_t a = h.lookup(20, 1), b = h.lookup(21, 2), c = h.lookup(22, 3);
  h.name(a, "Phone");
  h.makeKid(b);
  TEST_ASSERT_TRUE(help::situationOf(h.b, a).who.known);
  TEST_ASSERT_TRUE(help::situationOf(h.b, b).who.known);
  TEST_ASSERT_FALSE(help::situationOf(h.b, c).who.known);
  TEST_ASSERT_FALSE(help::situationOf(h.b, ip(99)).who.known);
  TEST_ASSERT_TRUE(help::situationOf(h.b, a).who.key.hasMac);
}

}  // namespace

void runServiceTests();
void runServiceTests() {
  RUN_TEST(test_rules_that_are_off_after_a_crash_are_not_gone_over);
  RUN_TEST(test_no_rule_while_the_own_ones_cannot_be_read);
  RUN_TEST(test_an_answer);
  RUN_TEST(test_a_rule_that_is_not_saved_leaves_the_request);
  RUN_TEST(test_a_name_whose_answer_is_gone_can_be_asked_for_and_opened);
  RUN_TEST(test_no_rule_for_good_without_an_answer_while_the_home_is_guarded);
  RUN_TEST(test_the_list_says_when_nobody_knows_where_a_name_leads);
  RUN_TEST(test_a_pause_changes_neither_what_the_owner_sees_nor_may);
  RUN_TEST(test_limits_of_the_profile_are_the_devices_own);
  RUN_TEST(test_the_list_for_the_owner);
  RUN_TEST(test_always_while_the_hour_runs);
  RUN_TEST(test_always_while_the_hour_runs_keeps_the_own_rules);
  RUN_TEST(test_two_hours_for_one_name);
  RUN_TEST(test_only_pauses_that_hold_are_listed);
  RUN_TEST(test_a_device_that_was_named_since_is_known);
  RUN_TEST(test_a_request_without_a_mac_never_becomes_a_named_devices);
  RUN_TEST(test_a_name_counts_before_old_requests_go);
  RUN_TEST(test_a_name_counts_for_what_was_used_up);
  RUN_TEST(test_an_answer_for_a_device_that_has_moved);
  RUN_TEST(test_a_device_without_its_name_is_unknown);
  RUN_TEST(test_the_state_of_a_device);
  RUN_TEST(test_the_state_of_a_device_with_a_profile);
  RUN_TEST(test_who_is_known_to_the_owner);
  RUN_TEST(test_a_name_that_was_found_makes_nobody_known);
}
