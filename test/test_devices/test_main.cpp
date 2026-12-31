// Tests for lib/core/clients/device_*: names, types and bans that follow a device to a new
// address, on a simulated network (who has which address, what the ARP table knows).

#include <unity.h>

#include <cstring>
#include <map>
#include <memory>
#include <string>
#include <tuple>
#include <vector>

#include "clients/device_store.h"
#include "fakes/capturing_logger.h"
#include "fakes/fake_clock.h"
#include "fakes/heap_memory.h"
#include "fakes/mem_file_system.h"

using clients::ClientDirectory;
using clients::DeviceKey;
using clients::DeviceList;
using clients::DeviceStatus;
using clients::DeviceStore;
using clients::DeviceType;
using clients::DeviceView;

static constexpr const char* kBans = "/banned.txt";
static constexpr const char* kNames = "/devices.txt";
static constexpr uint64_t kHour = 3600 * 1000;

static uint32_t ip(uint8_t last, uint8_t net = 1) {
  const uint8_t b[4] = {192, 168, net, last};
  uint32_t v;
  memcpy(&v, b, 4);
  return v;
}

static DeviceKey at(uint32_t address, uint8_t mac = 0) {  // mac: its last byte, 0 = unknown
  DeviceKey k;
  k.ip = address;
  if ((k.hasMac = mac != 0)) {
    k.mac[0] = 0x02;
    k.mac[5] = mac;
  }
  return k;
}

struct CheckedLock final : hal::ILock {
  void lock() override {
    TEST_ASSERT_FALSE(held);
    held = true;
  }
  void unlock() override { held = false; }
  bool held = false;
};

struct Arp final : hal::IArpTable {
  explicit Arp(CheckedLock& l) : lock(l) {}
  bool macOf(uint32_t address, uint8_t (&mac)[6]) override {
    TEST_ASSERT_FALSE(lock.held);
    asked++;
    const auto it = table.find(address);
    if (it == table.end()) return false;
    memcpy(mac, at(0, it->second).mac, 6);
    return true;
  }
  CheckedLock& lock;
  std::map<uint32_t, uint8_t> table;
  int asked = 0;
};

struct Moves final : clients::IAddressChanges {
  explicit Moves(CheckedLock& l) : lock(l) {}
  void addressChanged(uint32_t from, uint32_t to) override {
    TEST_ASSERT_FALSE(lock.held);
    // As the chart counters do it.
    if (counts.count(from)) {
      counts[to] += counts[from];
      counts.erase(from);
    }
    calls++;
  }
  CheckedLock& lock;
  std::map<uint32_t, int> counts;
  int calls = 0;
};

struct Net {
  MemFileSystem fs;
  CheckedLock lock;
  Arp arp{lock};
  Moves moves{lock};
  CapturingLogger log;
  FakeClock clock;
  std::unique_ptr<DeviceStore> store;

  explicit Net(const std::string& bans = "", const std::string& names = "") {
    if (!bans.empty()) put(kBans, bans);
    if (!names.empty()) put(kNames, names);
    fs.onWrite = [this] { TEST_ASSERT_FALSE_MESSAGE(lock.held, "flash written under the DNS lock"); };
    boot();
  }
  void boot() {
    store.reset(new DeviceStore(fs, {}, HeapMemory::get(), lock, arp, log, clock));
    store->begin(&moves);
  }
  void put(const char* path, const std::string& text) {
    fs.put(path, MemFileSystem::Bytes(text.begin(), text.end()));
  }
  std::string file(const char* path) {
    const auto it = fs.files().find(path);
    return it == fs.files().end() ? "<no file>" : std::string(it->second.begin(), it->second.end());
  }
  // One lookup by the device `mac` (0 = its MAC isn't known) from `address`. True: blocked.
  bool ask(uint32_t address, uint8_t mac) {
    if (mac)
      arp.table[address] = mac;
    else
      arp.table.erase(address);
    return again(address);
  }
  bool again(uint32_t address) {  // whatever the ARP table says
    const bool banned = store->checkBanned(address);
    if (!banned) store->record(address, false);
    moves.counts[address]++;
    return banned;
  }
  void wait(uint64_t ms) { clock.advanceMs(ms); }
  DeviceStatus toggle(const DeviceKey& k, bool want) {
    bool banned = !want;
    const DeviceStatus st = store->toggleBan(k, banned);
    if (st == DeviceStatus::kOk) TEST_ASSERT_EQUAL(want, banned);
    return st;
  }
  void ban(uint32_t address) { TEST_ASSERT_TRUE(toggle(at(address), true) == DeviceStatus::kOk); }
  void unban(uint32_t address) { TEST_ASSERT_TRUE(toggle(at(address), false) == DeviceStatus::kOk); }
  DeviceStatus name(const DeviceKey& k, const char* n, DeviceType t = DeviceType::kNone) {
    return store->setName(k, n, strlen(n), &t);
  }
  bool isShared(uint8_t mac) {
    DeviceView v;
    for (size_t cursor = 0; store->next(cursor, v);)  // describe() for each device
      if (v.key.sameMac(at(0, mac))) return v.key.shared;
    TEST_FAIL_MESSAGE("no device with this MAC");
    return false;
  }
  void takeTurns(uint8_t a, uint8_t b, uint8_t mac) {
    for (int i = 0; i < 4; i++) {
      wait(DeviceStore::kRecheckMs);
      ask(ip(i % 2 ? b : a), mac);
    }
  }
  // "20=phone!:3 -=tv": all devices, ! banned, :lookups, "-" no address, ? not seen.
  std::string all() {
    std::string out;
    size_t cursor = 0;
    DeviceView v;
    while (store->next(cursor, v)) {
      if (!out.empty()) out += ' ';
      out += v.key.ip ? std::to_string(reinterpret_cast<uint8_t*>(&v.key.ip)[3]) : "-";
      if (v.name[0]) out += std::string("=") + v.name;
      if (v.banned) out += '!';
      out += v.seen ? ":" + std::to_string(v.blocked + v.allowed) : "?";
      if (v.key.hasMac && !v.key.shared) out += 'm';
    }
    return out;
  }
};

void setUp() {
  HeapMemory::reset();
}
void tearDown() {
  HeapMemory::reset();
  TEST_ASSERT_EQUAL(0, HeapMemory::used);
}

// ---- text ---------------------------------------------------------------------------------

static bool nameOk(const std::string& s, const char* want = nullptr) {
  char out[clients::kMaxNameBytes + 1] = "?";
  size_t n = 0;
  const bool ok = clients::parseDeviceName(s.data(), s.size(), out, n);
  if (ok) TEST_ASSERT_EQUAL_STRING(want ? want : s.c_str(), out);
  if (ok) TEST_ASSERT_EQUAL(strlen(out), n);
  return ok;
}

static void test_names() {
  TEST_ASSERT_TRUE(nameOk("Dana's \"phone\" #1 | - \\ <b>"));
  TEST_ASSERT_TRUE(nameOk("  Küche  ", "Küche"));
  TEST_ASSERT_TRUE(nameOk(""));
  TEST_ASSERT_TRUE(nameOk("   ", ""));
  std::string wide;
  for (int i = 0; i < 32; i++) wide += "\xF0\x9F\x93\xB1";  // 32 characters, 128 bytes
  TEST_ASSERT_TRUE(nameOk(wide));
  TEST_ASSERT_FALSE(nameOk(wide + "x"));
  TEST_ASSERT_TRUE(nameOk(std::string(32, 'x')));
  TEST_ASSERT_FALSE(nameOk(std::string(33, 'x')));
  for (const std::string& bad :
       {std::string("a\nb"), std::string("a\rb"), std::string("a\tb"), std::string("a\0b", 3),
        std::string("\x7F"), std::string("\xC2\x85"), std::string("\xE2\x80\xA8"),
        std::string("\xE2\x80\xA9"),  // line breaks
        std::string("\x80"), std::string("\xC3"), std::string("a\xE2\x82"), std::string("\xC0\xAF"),
        std::string("\xE0\x80\xAF"), std::string("\xED\xA0\x80"), std::string("\xF4\x90\x80\x80"),
        std::string("\xFF"), std::string("\xF0\x80\x80\x80"), std::string("\xC3(")})
    TEST_ASSERT_FALSE(nameOk(bad));
}

// U+200B, 200E, 200F, 061C, 202A, 202E, 2060, 2066, 2069, FEFF
static const char* const kHidden[] = {"\xE2\x80\x8B", "\xE2\x80\x8E", "\xE2\x80\x8F", "\xD8\x9C",
                                      "\xE2\x80\xAA", "\xE2\x80\xAE", "\xE2\x81\xA0", "\xE2\x81\xA6",
                                      "\xE2\x81\xA9", "\xEF\xBB\xBF"};

static void test_names_that_look_like_others() {
  for (const char* h : kHidden) {
    TEST_ASSERT_FALSE(nameOk(std::string("Da") + h + "na"));
    TEST_ASSERT_FALSE(nameOk(h));
  }
  // Their neighbours are fine, and so are the joiner that emoji are made with and the non-joiner of
  // normal Persian spelling ("phones").
  const char* phones = "\xDA\xAF\xD9\x88\xD8\xB4\xDB\x8C\xE2\x80\x8C\xD9\x87\xD8\xA7";
  TEST_ASSERT_TRUE(nameOk(phones));
  TEST_ASSERT_FALSE(nameOk("\xE2\x80\x8C"));
  TEST_ASSERT_TRUE(
      nameOk("a\xE2\x80\x90"
             "b"));
  TEST_ASSERT_TRUE(nameOk("\xF0\x9F\x91\xA9\xE2\x80\x8D\xF0\x9F\x92\xBB"));
  TEST_ASSERT_TRUE(nameOk("\xE2\x9D\xA4\xEF\xB8\x8F"));  // a heart and its variant
  TEST_ASSERT_TRUE(
      nameOk("a\xC2\xA0"
             "b"));
  // Nothing to see: a joiner, no-break space, wide space, Hangul filler, Braille blank, variant, tag.
  for (const char* blank : {"\xE2\x80\x8D", "\xC2\xA0", "\xE3\x80\x80 \xE3\x80\x80", "\xE3\x85\xA4",
                            "\xE2\xA0\x80", "\xEF\xB8\x8F", "\xF3\xA0\x81\x81"})
    TEST_ASSERT_FALSE(nameOk(blank));
}

static std::string savedName(const std::string& s) {
  char out[clients::kMaxNameBytes + 1] = "?";
  size_t n = 0;
  if (!clients::parseSavedDeviceName(s.data(), s.size(), out, n)) return "refused";
  TEST_ASSERT_EQUAL(strlen(out), n);
  return out;
}

static void test_a_saved_name_is_read_without_what_is_not_allowed_any_more() {
  for (const char* h : kHidden) {
    TEST_ASSERT_EQUAL_STRING("Dana", savedName(std::string(h) + "Da" + h + "na" + h).c_str());
    TEST_ASSERT_EQUAL_STRING("a b", savedName(std::string(" ") + h + " a b " + h + " ").c_str());
    TEST_ASSERT_EQUAL_STRING("", savedName(h).c_str());
  }
  TEST_ASSERT_EQUAL_STRING("", savedName("\xC2\xA0").c_str());
  TEST_ASSERT_EQUAL_STRING(
      "a\xE2\x80\x8C"
      "b",
      savedName("a\xE2\x80\x8C"
                "b")
          .c_str());
  // What is left out doesn't count, the rest as ever.
  const std::string full(32, 'x');
  TEST_ASSERT_EQUAL_STRING(full.c_str(), savedName(kHidden[0] + full + kHidden[1] + "  ").c_str());
  TEST_ASSERT_EQUAL_STRING("refused", savedName(full + "y").c_str());
  TEST_ASSERT_EQUAL_STRING("refused", savedName("a\nb").c_str());
  TEST_ASSERT_EQUAL_STRING("refused", savedName("\xFF").c_str());
}

static void test_macs_types_and_addresses() {
  uint8_t mac[6];
  char text[clients::kMacText];
  const auto parse = [&](const char* s) { return clients::parseMac(s, strlen(s), mac); };
  TEST_ASSERT_TRUE(parse("AA:bb:0c:DD:ee:0f"));
  clients::formatMac(mac, text);
  TEST_ASSERT_EQUAL_STRING("aa:bb:0c:dd:ee:0f", text);
  for (const char* bad :
       {"", "aa:bb:cc:dd:ee", "aa:bb:cc:dd:ee:fg", "aa-bb-cc-dd-ee-ff", "aa:bb:cc:dd:ee:ff ",
        "00:00:00:00:00:00", "ff:ff:ff:ff:ff:ff", "01:00:5e:00:00:01"})
    TEST_ASSERT_FALSE_MESSAGE(parse(bad), bad);
  for (int t = 0; t <= static_cast<int>(DeviceType::kOther); t++) {
    const char* n = clients::deviceTypeName(static_cast<DeviceType>(t));
    DeviceType back = DeviceType::kOther;
    TEST_ASSERT_TRUE(clients::parseDeviceType(n, strlen(n), back));
    TEST_ASSERT_EQUAL(t, static_cast<int>(back));
  }
  DeviceType t;
  TEST_ASSERT_FALSE(clients::parseDeviceType("Phone", 5, t));
  uint32_t a;
  for (const char* bad : {"", "1.2.3", "1.2.3.4.5", "300.1.1.1", "1.2.3.4 ", "1..2.3", "0001.2.3.4"})
    TEST_ASSERT_FALSE_MESSAGE(clients::parseIp(bad, strlen(bad), a), bad);
}

// ---- bans follow the device ----------------------------------------------------------------

static void test_a_banned_device_is_blocked_at_its_new_address_from_the_first_lookup() {
  Net n;
  TEST_ASSERT_FALSE(n.ask(ip(20), 1));
  n.ban(ip(20));
  TEST_ASSERT_TRUE(n.ask(ip(20), 1));
  n.wait(5000);
  TEST_ASSERT_TRUE(n.ask(ip(77), 1));
  TEST_ASSERT_TRUE(n.store->isBanned(ip(77)));
  TEST_ASSERT_EQUAL_STRING("77!:3m", n.all().c_str());  // one device, one count
  TEST_ASSERT_EQUAL(1, n.moves.counts.size());
  TEST_ASSERT_EQUAL(3, n.moves.counts[ip(77)]);
  n.unban(ip(77));
  TEST_ASSERT_FALSE(n.ask(ip(77), 1));
  TEST_ASSERT_EQUAL_STRING("", n.file(kBans).c_str());
}

static void test_an_address_taken_over_is_free_at_once_or_after_two_seconds() {
  Net n;
  n.ask(ip(20), 1);
  n.ban(ip(20));
  n.wait(DeviceStore::kRecheckMs);
  TEST_ASSERT_FALSE(n.ask(ip(20), 2));  // the last check is long enough ago
  TEST_ASSERT_EQUAL_STRING("-!:1m 20:1m", n.all().c_str());
  TEST_ASSERT_FALSE(n.store->isBanned(ip(20)));
  TEST_ASSERT_TRUE(n.ask(ip(30), 1));  // and the banned one is still banned

  Net quick;
  quick.ask(ip(20), 1);
  quick.ban(ip(20));
  quick.wait(DeviceStore::kRecheckMs - 1);
  TEST_ASSERT_TRUE(quick.ask(ip(20), 2));  // the longest a stranger is blocked
  quick.wait(1);
  TEST_ASSERT_FALSE(quick.ask(ip(20), 2));
}

static void test_two_devices_swap_their_addresses() {
  Net n;
  n.ask(ip(20), 1);
  n.ask(ip(30), 2);
  n.name(at(ip(20)), "one");
  n.name(at(ip(30)), "two");
  n.ban(ip(20));
  n.wait(60000);
  TEST_ASSERT_TRUE(n.ask(ip(30), 1));
  TEST_ASSERT_EQUAL_STRING("30=one!:2m -=two:1m", n.all().c_str());
  TEST_ASSERT_FALSE(n.ask(ip(20), 2));
  TEST_ASSERT_EQUAL_STRING("30=one!:2m 20=two:2m", n.all().c_str());
  TEST_ASSERT_EQUAL(2, n.moves.counts[ip(30)]);
  TEST_ASSERT_EQUAL(2, n.moves.counts[ip(20)]);
  for (int i = 0; i < 5; i++) {
    n.wait(3000);
    TEST_ASSERT_TRUE(n.ask(ip(30), 1));
    TEST_ASSERT_FALSE(n.ask(ip(20), 2));
  }
  TEST_ASSERT_EQUAL_STRING("30=one!:7m 20=two:7m", n.all().c_str());
}

static void test_a_mac_learned_late() {
  Net n;
  n.ask(ip(20), 1);
  n.ban(ip(20));
  // Not in the ARP table yet: the lookups pass, and it is asked for again every 200 ms.
  TEST_ASSERT_FALSE(n.ask(ip(77), 0));
  const int asked = n.arp.asked;
  n.arp.table[ip(77)] = 1;
  n.wait(DeviceStore::kRetryMs - 1);
  TEST_ASSERT_FALSE(n.again(ip(77)));
  TEST_ASSERT_EQUAL(asked, n.arp.asked);
  n.wait(1);
  TEST_ASSERT_TRUE(n.again(ip(77)));
  TEST_ASSERT_EQUAL_STRING("77!:4m", n.all().c_str());
  // An entry that left the ARP table (it has 10) changes nothing.
  n.wait(5000);
  TEST_ASSERT_TRUE(n.ask(ip(77), 0));
}

static void test_behind_a_router_the_address_counts() {
  Net n;
  const uint32_t far = ip(20, 9);
  n.ask(far, 0);
  n.ban(far);
  TEST_ASSERT_TRUE(n.name(at(far), "far") == DeviceStatus::kOk);
  TEST_ASSERT_TRUE(n.ask(far, 0));
  TEST_ASSERT_EQUAL_STRING("192.168.9.20\n", n.file(kBans).c_str());
  TEST_ASSERT_EQUAL_STRING("- 192.168.9.20 192.168.9.20 - - far\n", n.file(kNames).c_str());
  for (int i = 0; i < 100; i++) {
    n.wait(100);
    n.ask(far, 0);
  }
  TEST_ASSERT_LESS_THAN(20, n.arp.asked);  // quick at first, then every 2 s
}

static void test_the_arp_table_is_not_read_for_every_lookup() {
  Net n;
  for (int i = 0; i < 1000; i++) n.ask(ip(20), 1);
  TEST_ASSERT_EQUAL(1, n.arp.asked);
}

static void test_a_ban_and_a_name_by_address_move_to_the_mac_without_a_duplicate() {
  Net n("192.168.1.20\n", "- 192.168.1.20 192.168.1.20 - tv Old\n");
  TEST_ASSERT_EQUAL_STRING("20=Old!?", n.all().c_str());
  TEST_ASSERT_TRUE(n.ask(ip(20), 1));
  TEST_ASSERT_EQUAL_STRING("20=Old!:1m", n.all().c_str());
  n.store->saveLearned();
  TEST_ASSERT_EQUAL_STRING("192.168.1.20\n#02:00:00:00:00:01 192.168.1.20 192.168.1.20 -\n",
                           n.file(kBans).c_str());
  TEST_ASSERT_EQUAL_STRING("02:00:00:00:00:01 192.168.1.20 192.168.1.20 - tv Old\n", n.file(kNames).c_str());
  n.boot();
  TEST_ASSERT_TRUE(n.ask(ip(44), 1));
}

// ---- several devices behind one MAC --------------------------------------------------------

static void test_a_repeater_keeps_the_ban_on_the_address_it_was_made_for() {
  Net n;
  n.ask(ip(20), 9);
  n.ban(ip(20));
  n.name(at(ip(20)), "kid");
  n.wait(3000);
  TEST_ASSERT_TRUE(n.ask(ip(21), 9));  // looks like the same device with a new address ...
  n.wait(3000);
  TEST_ASSERT_TRUE(n.ask(ip(20), 9));
  TEST_ASSERT_FALSE(n.isShared(9));
  n.wait(3000);
  TEST_ASSERT_FALSE(n.ask(ip(21), 9));  // ... until both have come back
  TEST_ASSERT_TRUE(n.isShared(9));
  for (int i = 0; i < 3; i++) {
    n.wait(3000);
    TEST_ASSERT_TRUE(n.ask(ip(20), 9));
    TEST_ASSERT_FALSE(n.ask(ip(21), 9));
    TEST_ASSERT_FALSE(n.ask(ip(22), 9));
  }
  TEST_ASSERT_TRUE(n.all().find("20=kid!") != std::string::npos);
  TEST_ASSERT_TRUE(n.all().find('m') == std::string::npos);
  // It is remembered, so nothing starts again after a restart, whoever asks first.
  n.store->saveLearned();
  TEST_ASSERT_EQUAL_STRING("192.168.1.20\n#02:00:00:00:00:09 192.168.1.20 192.168.1.20 shared\n",
                           n.file(kBans).c_str());
  TEST_ASSERT_EQUAL_STRING("02:00:00:00:00:09 192.168.1.20 192.168.1.20 shared - kid\n",
                           n.file(kNames).c_str());
  n.boot();
  TEST_ASSERT_FALSE(n.ask(ip(21), 9));
  TEST_ASSERT_TRUE(n.ask(ip(20), 9));
  n.wait(2 * kHour);
  TEST_ASSERT_FALSE(n.ask(ip(22), 9));
  TEST_ASSERT_TRUE(n.ask(ip(20), 9));
  TEST_ASSERT_EQUAL_STRING("21:1 20=kid!:2 22:1", n.all().c_str());  // three devices
  // Each gets its own name and ban, by address only.
  n.ban(ip(21));
  TEST_ASSERT_TRUE(n.name(at(ip(21)), "guest") == DeviceStatus::kOk);
  TEST_ASSERT_TRUE(n.toggle(at(0, 9), true) == DeviceStatus::kShared);
  n.unban(ip(20));
  TEST_ASSERT_FALSE(n.ask(ip(20), 9));
  TEST_ASSERT_TRUE(n.ask(ip(21), 9));
}

static void test_a_ban_comes_back_from_the_device_that_had_it_for_hours() {
  // Review I1: the banned tablet .20 is off, the TV .21 behind the same repeater asks.
  for (const bool restart : {false, true}) {
    Net n;
    n.ask(ip(20), 9);
    n.ban(ip(20));
    n.name(at(ip(20)), "tablet");
    for (int i = 0; i < 5; i++) {
      n.wait(kHour);
      n.ask(ip(21), 9);
      n.store->saveLearned();
    }
    TEST_ASSERT_EQUAL_STRING("192.168.1.21\n#02:00:00:00:00:09 192.168.1.21 192.168.1.20 -\n",
                             n.file(kBans).c_str());
    if (restart) n.boot();
    n.ask(ip(21), 9);
    for (int i = 0; i < 2; i++) {
      n.wait(5000);
      n.ask(ip(20), 9);
      n.wait(5000);
      n.ask(ip(21), 9);
    }
    n.wait(5000);
    TEST_ASSERT_TRUE(n.ask(ip(20), 9));
    TEST_ASSERT_FALSE(n.ask(ip(21), 9));
    DeviceView v;
    n.store->describe(ip(21), v);
    TEST_ASSERT_EQUAL_STRING("", v.name);
    n.store->describe(ip(20), v);
    TEST_ASSERT_EQUAL_STRING("tablet", v.name);
  }
}

// The banned tablet .20 asks every minute, `plugs` others behind the same MAC every 15 minutes, at
// different times. How often one of them is blocked in three days.
static int wronglyBlocked(uint8_t plugs) {
  Net n;
  n.ask(ip(20), 9);
  n.ban(ip(20));
  int wrong = 0;
  for (int minute = 1; minute <= 3 * 24 * 60; minute++) {
    n.wait(30 * 1000);
    for (uint8_t p = 0; p < plugs; p++) {
      if (minute % 15 != p + 1) continue;
      n.wait(3000);
      wrong += n.ask(ip(static_cast<uint8_t>(21 + p)), 9);
    }
    n.wait(30 * 1000);
    n.ask(ip(20), 9);
  }
  TEST_ASSERT_TRUE(n.ask(ip(20), 9));
  return wrong;
}

static void test_devices_that_ask_seldom_behind_a_repeater() {
  // Review N1: with 10 minutes between two lookups they never took turns.
  std::string all;
  for (uint8_t plugs = 1; plugs <= 10; plugs++) all += std::to_string(wronglyBlocked(plugs)) + " ";
  TEST_ASSERT_EQUAL_STRING("2 3 4 5 5 5 5 5 5 5 ", all.c_str());
}

static void test_many_devices_that_take_turns() {
  for (uint8_t count = 2; count <= 8; count++) {
    Net n;
    n.ask(ip(20), 9);
    n.ban(ip(20));
    for (int i = 0; i < 4; i++)
      for (uint8_t d = 20; d < 20 + count; d++) {
        n.wait(1000);
        const bool banned = n.ask(ip(d), 9);
        if (i > 1) TEST_ASSERT_EQUAL_MESSAGE(d == 20, banned, n.all().c_str());
      }
  }
}

static void test_sharing_ends_after_a_day_with_one_address() {
  Net n;
  n.ask(ip(20), 9);
  n.ban(ip(20));
  n.takeTurns(20, 21, 9);
  TEST_ASSERT_TRUE(n.isShared(9));
  for (int h = 0; h < 23; h++) {
    n.wait(kHour);
    TEST_ASSERT_TRUE(n.ask(ip(20), 9));
  }
  TEST_ASSERT_TRUE(n.isShared(9));
  n.wait(2 * kHour);
  TEST_ASSERT_TRUE(n.ask(ip(20), 9));
  TEST_ASSERT_FALSE(n.isShared(9));
  n.store->saveLearned();
  TEST_ASSERT_EQUAL_STRING("192.168.1.20\n#02:00:00:00:00:09 192.168.1.20 192.168.1.20 -\n",
                           n.file(kBans).c_str());
  TEST_ASSERT_TRUE(n.ask(ip(77), 9));  // follows it again
  // Both in use: it goes on for days.
  Net both;
  both.ask(ip(20), 9);
  both.ban(ip(20));
  both.takeTurns(20, 21, 9);
  for (int h = 0; h < 100; h++) {
    both.wait(kHour);
    TEST_ASSERT_TRUE(both.ask(ip(20), 9));
    if (h % 10 == 0) TEST_ASSERT_FALSE(both.ask(ip(21), 9));
  }
  TEST_ASSERT_TRUE(both.isShared(9));
}

static void test_sharing_goes_on_while_the_banned_device_is_off() {
  // The TV .21 is the only one that asks for three days: it must not inherit the tablet's ban.
  Net n;
  n.ask(ip(20), 9);
  n.ban(ip(20));
  n.name(at(ip(20)), "tablet");
  n.takeTurns(20, 21, 9);
  for (int h = 0; h < 72; h++) {
    n.wait(kHour);
    TEST_ASSERT_FALSE(n.ask(ip(21), 9));
  }
  TEST_ASSERT_TRUE(n.isShared(9));
  n.store->saveLearned();
  TEST_ASSERT_EQUAL_STRING("192.168.1.20\n#02:00:00:00:00:09 192.168.1.20 192.168.1.20 shared\n",
                           n.file(kBans).c_str());
  DeviceView v;
  n.store->describe(ip(21), v);
  TEST_ASSERT_EQUAL_STRING("", v.name);
  TEST_ASSERT_TRUE(n.ask(ip(20), 9));
  // The same for a name alone, and for two devices the owner told apart.
  Net named;
  named.ask(ip(20), 9);
  named.name(at(ip(20)), "tablet");
  named.takeTurns(20, 21, 9);
  for (int h = 0; h < 30; h++) {
    named.wait(kHour);
    named.ask(ip(21), 9);
  }
  named.store->describe(ip(21), v);
  TEST_ASSERT_EQUAL_STRING("", v.name);
  // The cost: one device taken for two is free elsewhere, until it is back or banned there.
  Net one;
  one.ask(ip(20), 1);
  one.ban(ip(20));
  one.takeTurns(20, 30, 1);
  one.wait(30 * kHour);
  TEST_ASSERT_FALSE(one.ask(ip(30), 1));
  one.wait(5000);
  TEST_ASSERT_TRUE(one.ask(ip(20), 1));
  one.ban(ip(30));
  TEST_ASSERT_TRUE(one.ask(ip(30), 1));
}

static void test_sharing_ends_by_the_ban_whatever_the_name_was_made_for() {
  Net n;
  n.ask(ip(20), 9);
  n.name(at(ip(20)), "tablet");
  n.wait(5000);
  n.ask(ip(30), 9);
  n.ban(ip(30));
  n.takeTurns(20, 30, 9);
  n.takeTurns(20, 30, 9);
  TEST_ASSERT_TRUE(n.isShared(9));
  n.wait(25 * kHour);
  n.ask(ip(20), 9);
  TEST_ASSERT_TRUE(n.isShared(9));  // where only the name is
  n.wait(25 * kHour);
  TEST_ASSERT_TRUE(n.ask(ip(30), 9));
  TEST_ASSERT_FALSE(n.isShared(9));
}

static void test_the_same_round_trip_twice_in_a_day() {
  const auto trip = [](Net& n, uint8_t via) {
    n.wait(5000);
    n.ask(ip(via), 1);
    n.wait(5000);
    n.ask(ip(20), 1);
  };
  const auto start = [](Net& n) {
    n.ask(ip(20), 1);
    n.ban(ip(20));
  };
  Net twice;  // the cost: by address then
  start(twice);
  trip(twice, 30);
  twice.wait(20 * kHour);
  trip(twice, 30);
  TEST_ASSERT_TRUE(twice.isShared(1));
  TEST_ASSERT_TRUE(twice.ask(ip(20), 1));
  TEST_ASSERT_FALSE(twice.ask(ip(30), 1));
  Net daily;
  start(daily);
  for (int i = 0; i < 5; i++) {
    trip(daily, 30);
    daily.wait(25 * kHour);
  }
  TEST_ASSERT_FALSE(daily.isShared(1));
  Net others;
  start(others);
  for (uint8_t via : {30, 40, 50, 60}) trip(others, via);
  TEST_ASSERT_FALSE(others.isShared(1));
  trip(others, 70);  // so many are a repeater
  TEST_ASSERT_TRUE(others.isShared(1));
}

static void test_two_devices_that_fight_for_an_address_are_not_a_repeater() {
  Net n;
  n.ask(ip(20), 1);
  n.ban(ip(20));
  for (int i = 0; i < 20; i++) {
    n.wait(5000);
    TEST_ASSERT_FALSE(n.ask(ip(20), 2));
    n.wait(5000);
    TEST_ASSERT_TRUE(n.ask(ip(20), 1));
  }
  TEST_ASSERT_FALSE(n.isShared(1));
}

static void test_address_changes_are_not_a_repeater() {
  // Review I2.
  for (const std::vector<uint8_t>& way :
       std::vector<std::vector<uint8_t>>{{20, 30, 20, 40},
                                         {20, 30, 40, 50},
                                         {20, 30, 20, 40, 20, 50},
                                         {20, 30, 40, 50, 60, 70, 80, 90, 95}}) {
    Net n;
    n.ask(ip(20), 1);
    n.ban(ip(20));
    for (uint8_t d : way) {
      n.wait(3 * 60 * 1000);
      TEST_ASSERT_TRUE_MESSAGE(n.ask(ip(d), 1), n.all().c_str());
    }
    TEST_ASSERT_FALSE(n.isShared(1));
    n.store->saveLearned();
    n.boot();
    TEST_ASSERT_TRUE(n.ask(ip(way.back()), 1));
    TEST_ASSERT_TRUE(n.ask(ip(99), 1));
  }
  // Back to an address of an hour ago is no turn.
  Net late;
  late.ask(ip(20), 1);
  late.ban(ip(20));
  late.wait(5000);
  late.ask(ip(30), 1);
  late.wait(kHour);
  for (uint8_t d : {40, 30, 20}) {
    late.ask(ip(d), 1);
    late.wait(5000);
  }
  TEST_ASSERT_FALSE(late.isShared(1));
  // Two DHCP servers, a new address every 20 minutes.
  Net n;
  n.ask(ip(20), 1);
  n.ban(ip(20));
  for (int i = 0; i < 50; i++) {
    n.wait(20 * 60 * 1000);
    TEST_ASSERT_TRUE(n.ask(ip(i % 2 ? 20 : 30), 1));
  }
}

static void test_a_shared_ban_holds_at_its_address_whatever_mac_is_there() {
  // Review I4: the banned device moves from the repeater to the main access point and back.
  Net n;
  n.ask(ip(20), 9);
  n.ban(ip(20));
  n.takeTurns(20, 21, 9);
  for (int i = 0; i < 3; i++) {
    n.wait(5000);
    TEST_ASSERT_TRUE(n.ask(ip(20), 1));
    TEST_ASSERT_FALSE(n.ask(ip(21), 9));
    n.wait(5000);
    TEST_ASSERT_TRUE(n.ask(ip(20), 9));
  }
  n.store->saveLearned();
  TEST_ASSERT_EQUAL_STRING("192.168.1.20\n#02:00:00:00:00:09 192.168.1.20 192.168.1.20 shared\n",
                           n.file(kBans).c_str());
  TEST_ASSERT_EQUAL_STRING("-:9m 21:4 20!:1", n.all().c_str());
  // An entry that isn't shared: a take-over.
  Net own;
  own.ask(ip(20), 1);
  own.ban(ip(20));
  own.wait(5000);
  TEST_ASSERT_FALSE(own.ask(ip(20), 9));
  own.wait(5000);
  TEST_ASSERT_TRUE(own.ask(ip(20), 1));
}

static void test_a_shared_entry_that_has_no_address_gets_the_first() {
  Net n("#02:00:00:00:00:09 - - shared\n");
  TEST_ASSERT_TRUE(n.ask(ip(20), 9));
  n.takeTurns(20, 21, 9);
  TEST_ASSERT_TRUE(n.ask(ip(20), 9));
  TEST_ASSERT_FALSE(n.ask(ip(21), 9));
  // Found out to be shared before it has one.
  auto l = clients::makeDeviceList(HeapMemory::get());
  l->addBan(at(0, 9));
  DeviceKey k = at(ip(30), 9);
  k.shared = true;
  TEST_ASSERT_TRUE(l->learn(k, false).bans);
  TEST_ASSERT_TRUE(l->ban(0).shared);
  TEST_ASSERT_EQUAL_UINT32(ip(30), l->ban(0).madeFor);
}

static void test_two_bans_of_v0_10_0_behind_one_repeater_both_stay() {
  Net n("192.168.1.20\n192.168.1.21\n");
  for (int i = 0; i < 3; i++) {
    n.wait(5000);
    TEST_ASSERT_TRUE(n.ask(ip(20), 9));
    TEST_ASSERT_TRUE(n.ask(ip(21), 9));
  }
  n.store->saveLearned();
  n.boot();
  TEST_ASSERT_TRUE(n.ask(ip(20), 9));
  TEST_ASSERT_TRUE(n.ask(ip(21), 9));
  TEST_ASSERT_FALSE(n.ask(ip(22), 9));
  // Before that is found out: a ban by address at the last address of a ban by MAC is kept, too.
  Net early("192.168.1.20\n192.168.1.21\n");
  early.ask(ip(20), 9);
  early.wait(kHour);
  early.ask(ip(21), 9);
  early.wait(kHour);
  early.ask(ip(21), 9);
  early.store->saveLearned();
  early.boot();
  DeviceStatus why;
  TEST_ASSERT_EQUAL(2, early.store->completeBans(why)->bans());
}

static void test_a_device_that_changes_its_address_now_and_then_is_not_shared() {
  Net n;
  n.ask(ip(20), 1);
  n.ban(ip(20));
  for (int day = 0; day < 6; day++) {
    n.wait(24 * kHour);
    TEST_ASSERT_TRUE(n.ask(ip(day % 2 ? 20 : 30), 1));
  }
  TEST_ASSERT_EQUAL_STRING("20!:7m", n.all().c_str());
}

static void test_a_name_does_not_go_to_a_stranger_after_a_rollback() {
  // Review I3: v0.10.0 left only the address of the ban.
  Net n("192.168.1.20\n", "02:00:00:00:00:01 192.168.1.20 192.168.1.20 - phone Dana\n");
  TEST_ASSERT_TRUE(n.ask(ip(20), 2));
  DeviceView v;
  n.store->describe(ip(20), v);
  TEST_ASSERT_EQUAL_STRING("", v.name);
  n.ask(ip(77), 1);
  n.store->describe(ip(77), v);
  TEST_ASSERT_EQUAL_STRING("Dana", v.name);
  // The full lists fit side by side.
  auto all = clients::makeDeviceList(HeapMemory::get());
  for (uint8_t i = 1; i <= DeviceList::kMaxBans; i++) TEST_ASSERT_TRUE(all->addBan(at(ip(i))));
  for (uint8_t i = 1; i <= DeviceList::kMaxNamed; i++)
    TEST_ASSERT_TRUE(all->setName(at(ip(i), i), "x", 1, DeviceType::kNone));
}

static void test_a_device_without_a_mac_is_not_taken_for_an_absent_one() {
  // Review M1: .20 was Dana's last address; now somebody whose MAC isn't known has it.
  Net n("", "02:00:00:00:00:01 192.168.1.20 192.168.1.20 - phone Dana\n");
  TEST_ASSERT_FALSE(n.ask(ip(20), 0));
  n.ban(ip(20));
  TEST_ASSERT_TRUE(n.name(at(ip(20)), "guest") == DeviceStatus::kOk);
  TEST_ASSERT_EQUAL_STRING("192.168.1.20\n", n.file(kBans).c_str());
  TEST_ASSERT_TRUE(n.ask(ip(20), 0));
  TEST_ASSERT_FALSE(n.ask(ip(77), 1));
  TEST_ASSERT_EQUAL_STRING("20=guest!:2 77=Dana:1m", n.all().c_str());
}

static void test_the_last_address_of_a_device_that_is_elsewhere_says_nothing() {
  Net n;
  n.ask(ip(20), 1);
  n.ban(ip(20));
  n.wait(5000);
  n.ask(ip(77), 1);
  TEST_ASSERT_FALSE(n.ask(ip(20), 0));
  TEST_ASSERT_FALSE(n.store->isBanned(ip(20)));
  // Not seen since the start: by address, until the MAC says otherwise.
  Net early("192.168.1.20\n#02:00:00:00:00:01 192.168.1.20 192.168.1.20 -\n");
  TEST_ASSERT_TRUE(early.ask(ip(20), 0));
  early.wait(DeviceStore::kRetryMs);
  TEST_ASSERT_TRUE(early.ask(ip(77), 1));
  TEST_ASSERT_FALSE(early.ask(ip(20), 0));
}

static void test_which_entry_an_edit_changes() {
  const auto list = [] { return clients::makeDeviceList(HeapMemory::get()); };
  // A known MAC at somebody else's last address is somebody else; an unknown one may be them.
  auto l = list();
  l->addBan(at(ip(20), 1));
  TEST_ASSERT_FALSE(l->banned(at(ip(20), 2)));
  TEST_ASSERT_TRUE(l->banned(at(ip(20))));
  l->addBan(at(ip(20)));  // for whoever is there now, not for the absent one
  TEST_ASSERT_EQUAL(2, l->bans());
  // Both hit the device: one click frees it.
  l->unban(at(ip(20), 1));
  TEST_ASSERT_EQUAL(0, l->bans());
  // Without a MAC: the one by address only, the absent device keeps its ban.
  l->addBan(at(ip(20), 1));
  l->addBan(at(ip(20)));
  l->unban(at(ip(20)));
  TEST_ASSERT_EQUAL(1, l->bans());
  TEST_ASSERT_TRUE(l->ban(0).hasMac);
  l->unban(at(ip(20)));  // the owner sees it as banned: it goes
  TEST_ASSERT_EQUAL(0, l->bans());
  // A shared entry's name stays with that MAC.
  l = list();
  DeviceKey shared = at(ip(20), 9);
  shared.shared = true;
  l->setName(shared, "TV", 2, DeviceType::kNone);
  l->setName(at(ip(20), 1), "Dana", 4, DeviceType::kNone);
  TEST_ASSERT_EQUAL(2, l->named());
  TEST_ASSERT_EQUAL_STRING("TV", l->name(static_cast<size_t>(l->matchName(shared))).name);
  TEST_ASSERT_EQUAL_STRING("Dana", l->name(static_cast<size_t>(l->matchName(at(ip(20), 1)))).name);
}

static void test_a_ban_by_address_does_not_take_a_shared_mac() {
  auto l = clients::makeDeviceList(HeapMemory::get());
  l->addBan(at(ip(20)));
  DeviceKey k = at(ip(20), 9);
  k.shared = true;
  TEST_ASSERT_FALSE(l->learn(k, true).any());
  TEST_ASSERT_FALSE(l->ban(0).hasMac);
  // Two bans of one MAC, made for two addresses, are both read.
  const char two[] =
      "#02:00:00:00:00:09 192.168.1.20 192.168.1.20 -\n#02:00:00:00:00:09 192.168.1.20 192.168.1.21 -\n";
  l->parseBans(two, strlen(two));
  TEST_ASSERT_EQUAL(2, l->bans());
}

static void test_a_new_name_keeps_the_address_and_only_its_own_type() {
  // Review m6: correcting a name.
  Net n;
  n.ask(ip(20), 1);
  n.name(at(ip(20)), "Dnaa");
  n.wait(5000);
  n.ask(ip(30), 1);
  TEST_ASSERT_TRUE(n.name(at(ip(30)), "Dana") == DeviceStatus::kOk);
  DeviceStatus why;
  const auto l = n.store->completeNames(why);
  TEST_ASSERT_EQUAL(1, l->named());
  TEST_ASSERT_EQUAL_STRING("Dana", l->name(0).name);
  TEST_ASSERT_EQUAL_UINT32(ip(20), l->name(0).madeFor);
  // Review m5: a guest at Dana's last address, without a type and a known MAC.
  Net g("", "02:00:00:00:00:01 192.168.1.20 192.168.1.20 - phone Dana\n");
  g.ask(ip(20), 0);
  TEST_ASSERT_TRUE(g.store->setName(at(ip(20)), "guest", 5, nullptr) == DeviceStatus::kOk);
  DeviceView v;
  g.store->describe(ip(20), v);
  TEST_ASSERT_EQUAL_STRING("guest", v.name);
  TEST_ASSERT_TRUE(v.type == DeviceType::kNone);
}

static void test_a_ban_while_the_file_was_unreadable_is_added() {
  // Review m5: the file has a ban whose device was last at .20 but is at .77 now.
  Net n("192.168.1.20\n#02:00:00:00:00:01 192.168.1.20 192.168.1.20 -\n");
  n.fs.shortReadPath = kBans;
  n.fs.shortReadAt = 3;
  n.boot();
  n.fs.shortReadPath.clear();
  n.ask(ip(77), 1);
  n.ask(ip(20), 0);
  bool banned = false;
  TEST_ASSERT_TRUE(n.store->toggleBan(at(ip(20)), banned) == DeviceStatus::kOk);
  TEST_ASSERT_TRUE(banned);
  TEST_ASSERT_TRUE(n.ask(ip(20), 0));
}

static void test_a_new_address_is_noted_after_an_hour() {
  Net n;
  n.ask(ip(20), 1);
  n.ban(ip(20));
  n.wait(2 * kHour);
  n.ask(ip(20), 1);
  n.wait(5000);
  TEST_ASSERT_TRUE(n.ask(ip(30), 1));
  n.wait(30 * 60 * 1000);
  n.ask(ip(30), 1);
  n.store->saveLearned();
  TEST_ASSERT_EQUAL_STRING("192.168.1.20", n.file(kBans).substr(0, 12).c_str());
  n.wait(kHour);
  n.ask(ip(30), 1);
  n.store->saveLearned();
  TEST_ASSERT_EQUAL_STRING("192.168.1.30", n.file(kBans).substr(0, 12).c_str());
}

static void test_a_ban_for_a_device_whose_address_was_taken() {
  Net n;
  n.ask(ip(20), 1);
  n.wait(5000);
  n.ask(ip(20), 2);
  TEST_ASSERT_TRUE(n.toggle(at(0, 1), true) == DeviceStatus::kOk);
  n.ask(ip(20), 2);
  n.store->saveLearned();
  TEST_ASSERT_EQUAL_STRING("#02:00:00:00:00:01 - - -\n", n.file(kBans).c_str());
  TEST_ASSERT_TRUE(n.ask(ip(30), 1));
  n.store->saveLearned();
  TEST_ASSERT_EQUAL_STRING("192.168.1.30\n#02:00:00:00:00:01 192.168.1.30 192.168.1.30 -\n",
                           n.file(kBans).c_str());
}

static void test_no_ban_for_the_board_itself() {
  uint32_t self;
  TEST_ASSERT_TRUE(clients::parseIp("127.0.0.1", 9, self));
  TEST_ASSERT_FALSE(clients::deviceAddress(self));
  Net n("127.0.0.1\n192.168.1.20\n0.1.2.3\n");  // v0.10.0 took it
  TEST_ASSERT_EQUAL_STRING("20!?", n.all().c_str());
}

// ---- names ---------------------------------------------------------------------------------

static void test_names_follow_and_can_be_removed() {
  Net n;
  TEST_ASSERT_TRUE(n.name(at(ip(20)), "x") == DeviceStatus::kUnknown);
  TEST_ASSERT_TRUE(n.name(at(0, 1), "x") == DeviceStatus::kUnknown);
  n.ask(ip(20), 1);
  TEST_ASSERT_TRUE(n.name(at(0, 1), "Dana's phone", DeviceType::kPhone) == DeviceStatus::kOk);
  n.ask(ip(77), 1);
  DeviceView v;
  TEST_ASSERT_TRUE(n.store->describe(ip(77), v));
  TEST_ASSERT_EQUAL_STRING("Dana's phone", v.name);
  TEST_ASSERT_TRUE(v.type == DeviceType::kPhone);
  TEST_ASSERT_FALSE(n.store->describe(ip(20), v));
  TEST_ASSERT_TRUE(n.name(at(ip(77)), "") == DeviceStatus::kOk);
  TEST_ASSERT_EQUAL_STRING("", n.file(kNames).c_str());
  n.name(at(ip(77)), "a", DeviceType::kTv);
  TEST_ASSERT_TRUE(n.store->setName(at(ip(77)), "b", 1, nullptr) == DeviceStatus::kOk);
  TEST_ASSERT_TRUE(n.store->describe(ip(77), v));
  TEST_ASSERT_TRUE(v.type == DeviceType::kTv);
  n.store->setName(at(ip(77)), "", 0, nullptr);
  TEST_ASSERT_EQUAL_STRING("", n.file(kNames).c_str());
  n.name(at(ip(77)), "", DeviceType::kTv);  // a type alone
  n.boot();
  TEST_ASSERT_EQUAL_STRING("77?m", n.all().c_str());  // known, not seen since the start
  TEST_ASSERT_TRUE(n.name(at(0, 1), "x") == DeviceStatus::kOk);
}

static void test_a_list_entry_shows_no_address_that_somebody_else_has() {
  Net n("", "02:00:00:00:00:01 192.168.1.20 192.168.1.20 - - Dana\n");
  n.ask(ip(20), 2);
  TEST_ASSERT_EQUAL_STRING("20:1m -=Dana?m", n.all().c_str());
}

static void test_saved_names_with_hidden_characters_are_kept_without_them() {
  Net n("",
        "02:00:00:00:00:01 192.168.1.20 192.168.1.20 - - Da\xE2\x80\x8Bna\n"
        "02:00:00:00:00:02 192.168.1.21 192.168.1.21 - tv \xE2\x80\xAE\n");
  TEST_ASSERT_FALSE(n.store->namesIncomplete());
  n.ask(ip(20), 1);
  n.ask(ip(21), 2);
  DeviceView v;
  TEST_ASSERT_TRUE(n.store->describe(ip(20), v));
  TEST_ASSERT_EQUAL_STRING("Dana", v.name);
  TEST_ASSERT_TRUE(n.store->describe(ip(21), v));
  TEST_ASSERT_EQUAL_STRING("", v.name);
  TEST_ASSERT_TRUE(v.type == DeviceType::kTv);
}

static void test_the_log_filter_knows_former_addresses() {
  Net n;
  n.ask(ip(30), 2);
  n.wait(5000);
  n.ask(ip(20), 1);
  n.wait(5000);
  const uint64_t moved = n.clock.monotonicMs();
  n.ask(ip(30), 1);  // the address the other one had
  clients::AddressTime t[DeviceStore::kMaxTimes];
  TEST_ASSERT_EQUAL(2, n.store->addresses(ip(30), t));
  TEST_ASSERT_EQUAL_UINT32(ip(30), t[0].ip);
  TEST_ASSERT_EQUAL_UINT64(moved, t[0].fromMs);
  TEST_ASSERT_EQUAL_UINT32(ip(20), t[1].ip);
  TEST_ASSERT_EQUAL_UINT64(moved, t[1].untilMs);
  TEST_ASSERT_EQUAL(0, n.store->addresses(ip(99), t));
  // Review M3: also the first lookups, before its MAC was known.
  const uint64_t first = n.clock.monotonicMs();
  n.ask(ip(98), 0);
  n.wait(1000);
  n.ask(ip(98), 1);
  TEST_ASSERT_TRUE(n.store->addresses(ip(98), t) >= 3);
  TEST_ASSERT_EQUAL_UINT64(first, t[0].fromMs);
  TEST_ASSERT_EQUAL_UINT32(ip(30), t[n.store->addresses(ip(98), t) - 1].ip);
  TEST_ASSERT_EQUAL_UINT64(first, t[n.store->addresses(ip(98), t) - 1].untilMs);
  // Only the last few are kept.
  for (uint8_t d = 40; d < 60; d++) {
    n.wait(2 * kHour);
    n.ask(ip(d), 1);
  }
  TEST_ASSERT_EQUAL(DeviceStore::kMaxTimes, n.store->addresses(ip(59), t));
  TEST_ASSERT_EQUAL_UINT32(ip(58), t[DeviceStore::kMaxTimes - 1].ip);
}

// ---- limits, files, memory -----------------------------------------------------------------

static void test_full_lists() {
  Net n;
  for (size_t i = 0; i < DeviceList::kMaxBans; i++) n.ban(ip(static_cast<uint8_t>(i + 1), 2));
  TEST_ASSERT_TRUE(n.toggle(at(ip(99)), true) == DeviceStatus::kFull);
  for (size_t i = 0; i < DeviceList::kMaxNamed; i++) {
    const uint32_t a = ip(static_cast<uint8_t>(i + 1), 3);
    n.ask(a, static_cast<uint8_t>(i + 1));
    TEST_ASSERT_TRUE(n.name(at(a), "x") == DeviceStatus::kOk);
  }
  n.ask(ip(99), 200);
  TEST_ASSERT_TRUE(n.name(at(ip(99)), "one more") == DeviceStatus::kFull);
  TEST_ASSERT_TRUE(n.name(at(ip(5, 3)), "renamed") == DeviceStatus::kOk);
  n.unban(ip(1, 2));
  n.ban(ip(99));
  n.boot();
  size_t named = 0, banned = 0, cursor = 0;
  DeviceView v;
  while (n.store->next(cursor, v)) named += v.name[0] != 0, banned += v.banned;
  TEST_ASSERT_EQUAL(DeviceList::kMaxNamed, named);
  TEST_ASSERT_EQUAL(DeviceList::kMaxBans, banned);
}

static void test_the_longest_lists_fit_their_files() {
  auto l = clients::makeDeviceList(HeapMemory::get()), back = clients::makeDeviceList(HeapMemory::get());
  std::string wide;
  for (int i = 0; i < 32; i++) wide += "\xF0\x9F\x93\xB1";
  for (size_t i = 0; i < DeviceList::kMaxNamed; i++) {
    DeviceKey k = at(ip(static_cast<uint8_t>(100 + i), 255), static_cast<uint8_t>(i + 1));
    k.shared = true;
    TEST_ASSERT_TRUE(l->setName(k, wide.data(), wide.size(), DeviceType::kSpeaker));
    if (i < DeviceList::kMaxBans) TEST_ASSERT_TRUE(l->addBan(k));
  }
  std::vector<char> names(DeviceList::kMaxNamesText), bans(DeviceList::kMaxBansText);
  back->parseNames(names.data(), l->serializeNames(names.data(), names.size()));
  TEST_ASSERT_EQUAL(DeviceList::kMaxNamed, back->named());
  TEST_ASSERT_EQUAL_STRING(wide.c_str(), back->name(95).name);
  back->parseBans(bans.data(), l->serializeBans(bans.data(), bans.size()));
  TEST_ASSERT_EQUAL(DeviceList::kMaxBans, back->bans());
}

static void test_no_name_can_break_the_file() {
  for (const char* name : {"02:00:00:00:00:07 1.2.3.4 - - tv", "- - - -", "#", "a  b", "shared", "-"}) {
    Net n;
    n.ask(ip(20), 1);
    n.name(at(ip(20)), name, DeviceType::kTv);
    n.boot();
    DeviceView v;
    TEST_ASSERT_TRUE(n.store->describe(ip(20), v));
    TEST_ASSERT_EQUAL_STRING(name, v.name);
    TEST_ASSERT_EQUAL_STRING((std::string("20=") + name + "?m").c_str(), n.all().c_str());
  }
}

static void test_damaged_lines_are_skipped() {
  Net n(
      "192.168.0.5\r\n  192.168.0.6  \n\nnot an ip\n300.1.1.1\n0.0.0.0\n192.168.0.5\n#\n#x y\n"
      "#02:00:00:00:00:01\n#02:00:00:00:00:02 - - -\n#- - - -\n192.168.0.7",
      "\n- - - - - nobody\nzz 192.168.1.1 - - - x\n- 192.168.1.2 - - - a\x01\n"
      "- 192.168.1.3 - - toaster New\n- 192.168.1.3 - - - again\n- 192.168.1.4 -\n");
  TEST_ASSERT_EQUAL_STRING("5!? 6!? -!?m 7!? 3=New?", n.all().c_str());
  // A lost ban puts a device online again, a lost name does nothing.
  TEST_ASSERT_TRUE(n.store->bansIncomplete());
  TEST_ASSERT_FALSE(n.store->namesIncomplete());
  TEST_ASSERT_TRUE(n.log.count(hal::LogLevel::kWarn, "lines of /devices.txt left out") == 1);
}

static void test_which_lines_make_the_bans_incomplete() {
  const std::string good = "192.168.1.20\n#02:00:00:00:00:01 192.168.1.20 192.168.1.20 -\n";
  const auto lines = [](int from, int to) {
    std::string s;
    for (int i = from; i < to; i++) s += "192.168.1." + std::to_string(i) + "\n";
    return s;
  };
  for (const std::string& fine : {good, good + good, good + "\n  \n\r\n", good + "0.0.0.0\n127.0.0.1\n",
                                  good + "#02:00:00:00:00:02 192.168.1.21 192.168.1.21 - of newer firmware\n",
                                  lines(1, 33), lines(1, 33) + lines(1, 33)}) {
    Net n(fine);
    TEST_ASSERT_FALSE_MESSAGE(n.store->bansIncomplete(), fine.c_str());
  }
  for (const char* bad : {"192.168.1.2x\n", "192.168.1.\n", "x\n", "#\n", "#- - - -\n",
                          "#02:00:00:00:00:0x 192.168.1.21 192.168.1.21 -\n",
                          "#02:00:00:00:00:02 192.168.1.21 192.168.1.2/ -\n",
                          "#02:00:00:00:00:02 192.168.1.21 192.168.1.21\n"}) {
    const std::string file = bad + good;
    Net n(file);
    TEST_ASSERT_TRUE_MESSAGE(n.store->bansIncomplete(), bad);
    TEST_ASSERT_TRUE(n.ask(ip(20), 1));  // the others hold
    TEST_ASSERT_TRUE(n.toggle(at(ip(30)), true) == DeviceStatus::kNotLoaded);
    TEST_ASSERT_EQUAL_STRING(file.c_str(), n.file(kBans).c_str());
    bool readable = true;
    TEST_ASSERT_TRUE(n.store->startAgain(true, readable) == DeviceStatus::kOk);
    TEST_ASSERT_FALSE(readable || n.store->bansIncomplete());
    TEST_ASSERT_EQUAL_STRING(good.c_str(), n.file(kBans).c_str());
  }
  // Too many, or more text than any firmware writes.
  for (const std::string& much :
       {lines(1, 34), lines(1, 80), lines(1, 33) + std::string(DeviceList::kMaxBansText, '\n') + "x"}) {
    Net n(much);
    TEST_ASSERT_TRUE(n.store->bansIncomplete());
    TEST_ASSERT_TRUE(n.ask(ip(1), 1) && n.ask(ip(32), 2));
  }
}

// What v0.10.0 does with /banned.txt: reads 576 bytes, takes lines that are an address and
// nothing else, and writes those back when a ban changes.
static std::vector<std::string> v0100Bans(const std::string& file) {
  std::vector<std::string> out;
  const std::string text = file.substr(0, 32 * 16 + 64);
  size_t at = 0;
  while (at < text.size() && out.size() < 32) {
    const size_t nl = std::min(text.find('\n', at), text.size());
    uint32_t a;
    const std::string line = text.substr(at, nl - at);
    if (clients::parseIp(line.data(), line.size(), a)) out.push_back(line);
    at = nl + 1;
  }
  return out;
}

static void test_a_rollback_to_v0_10_0_and_back() {
  Net n;
  for (uint8_t d = 0; d < DeviceList::kMaxBans; d++) {
    n.ask(ip(static_cast<uint8_t>(200 + d), 200), static_cast<uint8_t>(d + 1));
    n.ban(ip(static_cast<uint8_t>(200 + d), 200));
  }
  n.wait(kHour);
  TEST_ASSERT_TRUE(n.ask(ip(33), 1));  // moved
  n.wait(kHour);
  n.ask(ip(33), 1);
  n.store->saveLearned();
  const std::vector<std::string> old = v0100Bans(n.file(kBans));
  TEST_ASSERT_EQUAL(DeviceList::kMaxBans, old.size());       // nobody is let in
  TEST_ASSERT_EQUAL_STRING("192.168.1.33", old[0].c_str());  // by the last address
  // It changes a ban and writes only addresses. Back on this firmware they apply at once and
  // move to the MAC.
  Net back(old[0] + "\n" + old[1] + "\n");
  TEST_ASSERT_TRUE(back.ask(ip(33), 1));
  back.wait(5000);
  TEST_ASSERT_TRUE(back.ask(ip(34), 1));
}

static void test_a_ban_leaves_an_address_that_went_to_somebody_else() {
  // So that v0.10.0 wouldn't ban the wrong device.
  Net n;
  n.ask(ip(20), 1);
  n.ban(ip(20));
  n.wait(5000);
  n.ask(ip(20), 2);
  n.store->saveLearned();
  TEST_ASSERT_EQUAL_STRING("#02:00:00:00:00:01 - 192.168.1.20 -\n", n.file(kBans).c_str());
  n.boot();
  TEST_ASSERT_FALSE(n.ask(ip(20), 2));
  TEST_ASSERT_TRUE(n.ask(ip(50), 1));
}

static void test_a_swap_is_in_the_file_before_it_is_settled() {
  Net n;
  n.ask(ip(20), 1);
  n.ask(ip(30), 2);
  n.ban(ip(20));
  n.wait(5000);
  n.ask(ip(20), 2);
  n.ask(ip(30), 1);
  n.store->saveLearned();
  TEST_ASSERT_EQUAL_STRING("192.168.1.30\n#02:00:00:00:00:01 192.168.1.30 192.168.1.20 -\n",
                           n.file(kBans).c_str());
}

static void test_unreadable_files_are_not_saved_over() {
  for (const bool bans : {true, false}) {
    Net n("192.168.1.20\n192.168.1.21\n",
          "- 192.168.1.20 192.168.1.20 - - a\n- 192.168.1.21 192.168.1.21 - - b\n");
    const char* path = bans ? kBans : kNames;
    const std::string before = n.file(path);
    n.fs.shortReadPath = path;
    n.fs.shortReadAt = bans ? 15 : 40;
    n.boot();
    TEST_ASSERT_EQUAL(!bans, n.store->namesIncomplete());
    TEST_ASSERT_EQUAL(bans, n.store->bansIncomplete());
    TEST_ASSERT_EQUAL_STRING(bans ? "20=a!? 21=b?" : "20=a!? 21!?", n.all().c_str());
    n.ask(ip(20), 1);
    n.store->saveLearned();
    const DeviceStatus st = bans ? n.toggle(at(ip(20)), false) : n.name(at(ip(20)), "new");
    TEST_ASSERT_TRUE(st == DeviceStatus::kNotLoaded);
    DeviceStatus why;
    TEST_ASSERT_NULL((bans ? n.store->completeBans(why) : n.store->completeNames(why)).get());
    TEST_ASSERT_TRUE(why == DeviceStatus::kNotLoaded);
    TEST_ASSERT_EQUAL_STRING(before.c_str(), n.file(path).c_str());
    n.fs.shortReadPath.clear();  // readable again: the next change has all of it
    TEST_ASSERT_TRUE((bans ? n.toggle(at(ip(20)), false) : n.name(at(ip(20)), "new")) == DeviceStatus::kOk);
    TEST_ASSERT_FALSE(n.store->namesIncomplete() || n.store->bansIncomplete());
    TEST_ASSERT_TRUE(n.all().find("21=b!") != std::string::npos);
  }
}

static void test_starting_again_without_what_cannot_be_read() {
  for (const bool bans : {true, false}) {
    Net n("192.168.1.20\n192.168.1.21\n",
          "- 192.168.1.20 192.168.1.20 - - a\n- 192.168.1.21 192.168.1.21 - - b\n");
    const char* path = bans ? kBans : kNames;
    const std::string before = n.file(path), other = n.file(bans ? kNames : kBans);
    bool readable;
    TEST_ASSERT_TRUE(n.store->startAgain(bans, readable) == DeviceStatus::kNotNeeded);
    n.fs.shortReadPath = path;
    n.fs.shortReadAt = bans ? 15 : 40;
    n.boot();
    TEST_ASSERT_TRUE(n.store->startAgain(!bans, readable) == DeviceStatus::kNotNeeded);  // the other file
    n.fs.failOpenWrite = true;
    TEST_ASSERT_TRUE(n.store->startAgain(bans, readable) == DeviceStatus::kNotSaved);
    TEST_ASSERT_TRUE(bans ? n.store->bansIncomplete() : n.store->namesIncomplete());
    TEST_ASSERT_EQUAL_STRING(before.c_str(), n.file(path).c_str());
    n.fs.failOpenWrite = false;
    n.fs.onChange = [&] {  // the damage is in the old file only
      if (!n.fs.files().count(path)) n.fs.shortReadPath.clear();
    };
    TEST_ASSERT_TRUE(n.store->startAgain(bans, readable) == DeviceStatus::kOk);
    TEST_ASSERT_FALSE(readable || n.store->namesIncomplete() || n.store->bansIncomplete());
    TEST_ASSERT_EQUAL_STRING(bans ? "192.168.1.20\n" : "- 192.168.1.20 192.168.1.20 - - a\n",
                             n.file(path).c_str());
    TEST_ASSERT_EQUAL_STRING(other.c_str(), n.file(bans ? kNames : kBans).c_str());
    // Changes work again, and what was left stays after a restart.
    TEST_ASSERT_TRUE((bans ? n.toggle(at(ip(21)), true) : n.name(at(ip(21)), "c")) == DeviceStatus::kOk);
    n.boot();
    TEST_ASSERT_EQUAL_STRING(bans ? "20=a!? 21=b!?" : "20=a!? 21=c!?", n.all().c_str());
  }
}

static void test_starting_again_finds_a_file_that_can_be_read_after_all() {
  Net n("192.168.1.20\n192.168.1.21\n");
  n.fs.shortReadPath = kBans;
  n.fs.shortReadAt = 15;
  n.boot();
  TEST_ASSERT_FALSE(n.ask(ip(21), 2));
  n.fs.shortReadPath.clear();
  bool readable = false;
  TEST_ASSERT_TRUE(n.store->startAgain(true, readable) == DeviceStatus::kOk);
  TEST_ASSERT_TRUE(readable);
  TEST_ASSERT_FALSE(n.store->bansIncomplete());
  TEST_ASSERT_TRUE(n.again(ip(21)));  // at once
}

static const std::string kThreeBans = "192.168.1.20\n192.168.1.21\n192.168.1.22\n";
static const std::string kThreeNames =
    "- 192.168.1.20 192.168.1.20 - - a\n- 192.168.1.21 192.168.1.21 - - b\n"
    "- 192.168.1.22 192.168.1.22 - - c\n";

// Starts again with the bans or names of a damaged file, of which `readable` bytes can be read.
static void startAgainAt(Net& n, bool bans, size_t readable) {
  const char* path = bans ? kBans : kNames;
  n.fs.shortReadPath = path;
  n.fs.shortReadAt = readable;
  n.fs.onChange = [&n, path] {  // the damage is in the old file only
    if (!n.fs.files().count(path)) n.fs.shortReadPath.clear();
  };
  bool all = true;
  TEST_ASSERT_TRUE(n.store->startAgain(bans, all) == DeviceStatus::kOk);
  TEST_ASSERT_FALSE(all || n.store->bansIncomplete() || n.store->namesIncomplete());
}

static void test_starting_again_keeps_the_read_that_got_further() {
  for (const bool bans : {true, false}) {
    const std::string& text = bans ? kThreeBans : kThreeNames;
    const char* path = bans ? kBans : kNames;
    const size_t line = text.size() / 3;
    const std::string two = text.substr(0, 2 * line);
    const char* const shown = bans ? "20!? 21!?" : "20=a? 21=b?";
    for (const bool later : {true, false}) {
      Net n(bans ? text : "", bans ? "" : text);
      n.fs.shortReadPath = path;
      n.fs.shortReadAt = later ? 5 : 2 * line + 5;
      n.boot();
      TEST_ASSERT_EQUAL_STRING(later ? "" : shown, n.all().c_str());
      startAgainAt(n, bans, later ? 2 * line + 5 : line + 5);
      TEST_ASSERT_EQUAL_STRING(shown, n.all().c_str());
      TEST_ASSERT_EQUAL_STRING(two.c_str(), n.file(path).c_str());
    }
  }
}

// Wherever the memory ran out at boot: the reset must not take the lists for empty.
static void test_starting_again_after_a_boot_without_memory() {
  for (const bool bans : {true, false}) {
    const std::string& text = bans ? kThreeBans : kThreeNames;
    const char* path = bans ? kBans : kNames;
    const size_t line = text.size() / 3;
    int incomplete = 0;
    for (size_t room = sizeof(DeviceList); room < 6 * sizeof(DeviceList); room += 512) {
      Net n(bans ? text : "", bans ? "" : text);
      n.store.reset(new DeviceStore(n.fs, {}, HeapMemory::get(), n.lock, n.arp, n.log, n.clock));
      HeapMemory::limit = HeapMemory::used + room;
      const bool begun = n.store->begin(nullptr);
      HeapMemory::limit = SIZE_MAX;
      if (!begun) continue;
      if (!(bans ? n.store->bansIncomplete() : n.store->namesIncomplete())) {
        TEST_ASSERT_EQUAL_STRING(bans ? "20!? 21!? 22!?" : "20=a? 21=b? 22=c?", n.all().c_str());
        continue;
      }
      incomplete++;
      TEST_ASSERT_EQUAL_STRING("", n.all().c_str());
      TEST_ASSERT_EQUAL_STRING(text.c_str(), n.file(path).c_str());
      startAgainAt(n, bans, 2 * line + 5);
      TEST_ASSERT_EQUAL_STRING(text.substr(0, 2 * line).c_str(), n.file(path).c_str());
      TEST_ASSERT_EQUAL_STRING(bans ? "20!? 21!?" : "20=a? 21=b?", n.all().c_str());
    }
    TEST_ASSERT_GREATER_THAN(20, incomplete);  // no room for the text, the read list or the next one
  }
}

static void test_bans_that_could_be_read_hold_while_the_file_is_damaged() {
  const std::string bans =
      "192.168.1.20\n192.168.1.21\n#02:00:00:00:00:01 192.168.1.20 192.168.1.20 -\n"
      "#02:00:00:00:00:02 192.168.1.21 192.168.1.21 -\n";
  Net n(bans);
  const std::string whole = n.file(kBans);
  TEST_ASSERT_FALSE(n.store->bansIncomplete());
  n.fs.shortReadPath = kBans;
  n.fs.shortReadAt = bans.size() - 20;  // in the line of the second device
  n.boot();
  TEST_ASSERT_TRUE(n.store->bansIncomplete());
  TEST_ASSERT_FALSE(n.store->namesIncomplete());
  TEST_ASSERT_TRUE(n.ask(ip(20), 1));
  TEST_ASSERT_TRUE(n.ask(ip(50), 1));  // it follows the device as always
  TEST_ASSERT_FALSE(n.ask(ip(30), 9));
  n.wait(DeviceStore::kSaveEveryMs);
  n.store->saveLearned();
  TEST_ASSERT_TRUE(n.toggle(at(ip(30)), true) == DeviceStatus::kNotLoaded);
  TEST_ASSERT_FALSE(n.again(ip(30)));
  TEST_ASSERT_TRUE(n.toggle(at(ip(50)), false) == DeviceStatus::kNotLoaded);
  TEST_ASSERT_TRUE(n.again(ip(50)));
  TEST_ASSERT_TRUE(n.store->bansIncomplete());
  TEST_ASSERT_EQUAL_STRING(whole.c_str(), n.file(kBans).c_str());
  // An import replaces it.
  const auto next = clients::makeDeviceList(HeapMemory::get());
  next->addBan(at(ip(30)));
  n.fs.onChange = [&n] {
    if (!n.fs.files().count(kBans)) n.fs.shortReadPath.clear();
  };
  TEST_ASSERT_TRUE(n.store->replaceBans(*next) == DeviceStatus::kOk);
  TEST_ASSERT_FALSE(n.store->bansIncomplete());
}

// The "#" line of a ban is lost, and its last address may be somebody else's by now.
static void test_a_ban_without_its_mac_does_not_move_while_bans_are_missing() {
  const std::string plain = "192.168.1.20\n192.168.1.21\n";
  Net n(plain + "#02:00:00:00:00:01 192.168.1.20 192.168.1.20 -\n#02:00:00:00:00:02 192.168.1.21 x\n",
        "- 192.168.1.21 192.168.1.21 - - b\n");
  TEST_ASSERT_TRUE(n.store->bansIncomplete());
  TEST_ASSERT_TRUE(n.ask(ip(21), 3));  // a visitor
  TEST_ASSERT_FALSE(n.ask(ip(40), 3));
  TEST_ASSERT_TRUE(n.ask(ip(21), 2));  // the device that was meant
  TEST_ASSERT_TRUE(n.ask(ip(20), 1));
  TEST_ASSERT_TRUE(n.ask(ip(50), 1));  // one with its line moves as always
  DeviceView v;
  TEST_ASSERT_TRUE(n.store->describe(ip(40), v));
  TEST_ASSERT_EQUAL_STRING("b", v.name);  // names go their own way
  // After the reset the bans are what the owner sees, and follow the devices again.
  bool readable;
  TEST_ASSERT_TRUE(n.store->startAgain(true, readable) == DeviceStatus::kOk);
  TEST_ASSERT_TRUE(n.again(ip(21)));
  TEST_ASSERT_TRUE(n.ask(ip(41), 2));
  TEST_ASSERT_TRUE(n.ask(ip(51), 1));
}

static void test_bans_by_address_are_tied_again_once_nothing_is_missing() {
  enum Way { kReset, kImport, kReadable };
  for (const Way way : {kReset, kImport, kReadable}) {
    Net n("192.168.1.20\n192.168.1.21\n#02:00:00:00:00:01 192.168.1.20 192.168.1.20 -\nx\n");
    TEST_ASSERT_TRUE(n.ask(ip(21), 2));
    TEST_ASSERT_FALSE(n.ask(ip(41), 2));  // the price: it got out
    TEST_ASSERT_TRUE(n.ask(ip(20), 1));
    TEST_ASSERT_TRUE(n.ask(ip(50), 1));  // with its "#" line there is no way out
    TEST_ASSERT_TRUE(n.ask(ip(21), 2));
    bool readable = false;
    if (way == kImport) {
      const auto next = clients::makeDeviceList(HeapMemory::get());
      next->addBan(at(ip(21)));
      TEST_ASSERT_TRUE(n.store->replaceBans(*next) == DeviceStatus::kOk);
    } else {
      if (way == kReadable) n.put(kBans, "192.168.1.21\n");
      TEST_ASSERT_TRUE(n.store->startAgain(true, readable) == DeviceStatus::kOk);
      TEST_ASSERT_EQUAL(way == kReadable, readable);
    }
    TEST_ASSERT_FALSE(n.store->bansIncomplete());
    TEST_ASSERT_TRUE(n.again(ip(21)));
    TEST_ASSERT_TRUE(n.ask(ip(42), 2));  // not 41 again: back and forth looks like a repeater
    n.wait(DeviceStore::kSaveEveryMs);
    n.store->saveLearned();
    TEST_ASSERT_TRUE(n.file(kBans).find("#02:00:00:00:00:02 ") != std::string::npos);
  }
}

// It asked while bans were missing, and nothing about it changes after the reset.
static void test_a_device_seen_before_the_reset_is_tied_after_it() {
  Net n("192.168.1.21\n192.168.1.22\n");
  n.fs.shortReadPath = kBans;
  n.fs.shortReadAt = 15;
  n.boot();
  TEST_ASSERT_TRUE(n.ask(ip(21), 2));
  startAgainAt(n, true, 15);  // the same again: the list isn't read anew
  TEST_ASSERT_TRUE(n.again(ip(21)));
  DeviceStatus why;
  const auto l = n.store->completeBans(why);
  TEST_ASSERT_EQUAL(1, l->bans());
  TEST_ASSERT_TRUE(l->ban(0).sameMac(at(0, 2).mac));
}

static void test_a_line_cut_short_bans_nobody_else() {
  Net n("192.168.1.20\n192.168.1.21\n");
  n.fs.shortReadPath = kBans;
  n.fs.shortReadAt = 24;  // "192.168.1.2"
  n.boot();
  TEST_ASSERT_EQUAL_STRING("20!?", n.all().c_str());
  TEST_ASSERT_FALSE(n.ask(ip(2), 5));
}

static void test_without_memory_bans_count_as_incomplete() {
  Net n("192.168.1.20\n", "- 192.168.1.20 192.168.1.20 - - a\n");
  n.store.reset(new DeviceStore(n.fs, {}, HeapMemory::get(), n.lock, n.arp, n.log, n.clock));
  HeapMemory::limit = HeapMemory::used + 100;  // not even for the table
  TEST_ASSERT_FALSE(n.store->begin(nullptr));
  TEST_ASSERT_TRUE(n.store->bansIncomplete() && n.store->namesIncomplete());
  bool readable;
  TEST_ASSERT_TRUE(n.store->startAgain(true, readable) == DeviceStatus::kNoMemory);
  TEST_ASSERT_EQUAL_STRING("192.168.1.20\n", n.file(kBans).c_str());
}

// Nothing mounted: an export must not take the lists for empty, and an import can't replace them.
static void test_without_a_file_system_bans_and_names_count_as_not_loaded() {
  Net n("192.168.1.20\n");
  n.fs.unmounted = true;
  n.boot();
  DeviceStatus why = DeviceStatus::kOk;
  TEST_ASSERT_NULL(n.store->completeBans(why).get());
  TEST_ASSERT_TRUE(why == DeviceStatus::kNotLoaded);
  TEST_ASSERT_NULL(n.store->completeNames(why).get());
  TEST_ASSERT_TRUE(why == DeviceStatus::kNotLoaded);
  TEST_ASSERT_TRUE(n.store->bansIncomplete() && n.store->namesIncomplete());
  const auto none = clients::makeDeviceList(HeapMemory::get());
  TEST_ASSERT_TRUE(n.store->replaceBans(*none) == DeviceStatus::kNotSaved);
  TEST_ASSERT_TRUE(n.store->replaceNames(*none) == DeviceStatus::kNotSaved);
  n.fs.unmounted = false;
  TEST_ASSERT_EQUAL_STRING("192.168.1.20\n", n.file(kBans).c_str());
}

static void test_failed_saves_change_nothing() {
  Net n;
  n.ask(ip(20), 1);
  n.fs.failOpenWrite = true;
  TEST_ASSERT_TRUE(n.toggle(at(ip(20)), true) == DeviceStatus::kNotSaved);
  TEST_ASSERT_TRUE(n.name(at(ip(20)), "x") == DeviceStatus::kNotSaved);
  TEST_ASSERT_FALSE(n.again(ip(20)));
  n.fs.failOpenWrite = false;
  HeapMemory::limit = HeapMemory::used + 100;
  TEST_ASSERT_TRUE(n.toggle(at(ip(20)), true) == DeviceStatus::kNoMemory);
  TEST_ASSERT_TRUE(n.name(at(ip(20)), "x") == DeviceStatus::kNoMemory);
  TEST_ASSERT_EQUAL_STRING("20:2m", n.all().c_str());
}

static void test_no_memory_at_boot() {
  Net n("192.168.1.20\n");
  HeapMemory::limit = HeapMemory::used;
  Net none;
  TEST_ASSERT_FALSE(none.ask(ip(20), 1));
  TEST_ASSERT_EQUAL_STRING("", none.all().c_str());
  TEST_ASSERT_TRUE(none.toggle(at(ip(20)), true) == DeviceStatus::kNoMemory);
  none.store->saveLearned();
}

static void test_what_is_found_out_is_saved_seldom() {
  Net n;
  n.ask(ip(20), 1);
  n.ban(ip(20));
  int writes = 0;
  const auto check = n.fs.onWrite;
  n.fs.onWrite = [&] {
    writes++;
    check();
  };
  for (int i = 0; i < 600; i++) {  // 20 minutes of a device that takes other addresses
    n.wait(2000);
    n.ask(ip(static_cast<uint8_t>(20 + i % 7)), static_cast<uint8_t>(1 + i % 3));
    n.store->saveLearned();
  }
  TEST_ASSERT_LESS_OR_EQUAL(3 * 3, writes);
}

static void test_import_replaces_one_part() {
  Net n("192.168.1.20\n", "- 192.168.1.20 192.168.1.20 - - a\n");
  n.ask(ip(20), 1);
  auto next = clients::makeDeviceList(HeapMemory::get());
  next->addBan(at(ip(50)));
  next->setName(at(0, 7), "imported", 8, DeviceType::kNone);
  TEST_ASSERT_TRUE(n.store->replaceBans(*next) == DeviceStatus::kOk);
  TEST_ASSERT_FALSE(n.again(ip(20)));
  TEST_ASSERT_EQUAL_STRING("20=a:2m 50!?", n.all().c_str());
  TEST_ASSERT_TRUE(n.store->replaceNames(*next) == DeviceStatus::kOk);
  TEST_ASSERT_EQUAL_STRING("20:2m 50!? -=imported?m", n.all().c_str());
  TEST_ASSERT_EQUAL_STRING("192.168.1.50\n", n.file(kBans).c_str());
}

static void test_the_directory_forgets_the_one_not_seen_for_longest() {
  std::unique_ptr<ClientDirectory> dir(new ClientDirectory);
  for (size_t i = 0; i < ClientDirectory::kMax; i++) dir->obtain(ip(static_cast<uint8_t>(i + 1)), 1000 + i);
  dir->find(ip(1))->lastSeenMs = 5000;
  dir->obtain(ip(1, 7), 6000);
  TEST_ASSERT_EQUAL(ClientDirectory::kMax, dir->count());
  TEST_ASSERT_EQUAL(1, dir->evictions());
  TEST_ASSERT_NOT_NULL(dir->find(ip(1)));
  TEST_ASSERT_NULL(dir->find(ip(2)));
  // A take-over in a full table.
  uint8_t mac[6] = {2, 0, 0, 0, 0, 1};
  dir->identify(ip(1), mac, 7000);
  mac[5] = 2;
  const auto r = dir->identify(ip(1), mac, 8000);
  TEST_ASSERT_EQUAL_UINT32(ip(1), r.entry->key.ip);
  TEST_ASSERT_EQUAL(ClientDirectory::kMax, dir->count());
}

// Devices that come, go, swap and share, against a simple model: what the owner said (which
// address or MAC, made for which address) never changes on its own; a banned device is blocked
// wherever it is, and nobody else is; behind a repeater that holds once two of them have asked in turn.
static void test_random_networks() {
  uint32_t seed = 12345;
  const auto chance = [&seed](uint32_t n) {
    seed = seed * 1103515245 + 12345;
    return (seed >> 16) % n;
  };
  constexpr uint8_t kOwn = 5, kDevices = 8, kRepeater = 9;  // the last three are behind it
  for (int round = 0; round < 60; round++) {
    Net n;
    uint32_t where[kDevices], before[kDevices];
    uint64_t movedMs[kDevices] = {};
    std::map<uint32_t, uint64_t> left[kDevices];                        // address -> when
    std::map<std::tuple<uint8_t, uint32_t, uint32_t>, uint64_t> trips;  // device, back to, from
    std::map<uint8_t, uint32_t> bans, names;                            // device -> made for
    const auto macOf = [](uint8_t d) { return d < kOwn ? static_cast<uint8_t>(d + 1) : kRepeater; };
    const auto ask = [&](uint8_t d) { return n.ask(where[d], macOf(d)); };
    const auto behindInTurns = [&] {
      for (int i = 0; i < 2; i++)
        for (uint8_t d = kOwn; d < kDevices; d++) {
          n.wait(DeviceStore::kRecheckMs);
          ask(d);
        }
      for (uint8_t d = kOwn; d < kDevices; d++)
        TEST_ASSERT_EQUAL_MESSAGE(bans.count(d) != 0, ask(d), n.all().c_str());
    };
    // The accepted cost: a device that comes back to two addresses within 10 minutes, makes the same
    // short round trip twice in a day, or many of them to one address, looks like a repeater. So the
    // devices don't do that here (tests of their own do).
    const auto like = [&](uint8_t d, uint32_t next) {
      const uint64_t now = n.clock.monotonicMs();
      const auto was = left[d].find(next);
      if (was == left[d].end() || now - was->second > ClientDirectory::kSharedWindowMs) return false;
      size_t same = 0;
      for (const auto& t : trips) {
        if (std::get<0>(t.first) != d || now - t.second > ClientDirectory::kTripsMs) continue;
        if (std::get<1>(t.first) == next) {
          if (std::get<2>(t.first) == where[d]) return true;
          same++;
        } else if (now - t.second <= ClientDirectory::kSharedWindowMs) {
          return true;
        }
      }
      if (same >= clients::ClientEntry::kTrips) return true;
      trips[std::make_tuple(d, next, where[d])] = was->second;
      return false;
    };
    const auto move = [&](uint8_t d, uint32_t next) {
      if (next == where[d]) return;
      before[d] = where[d];
      left[d][where[d]] = n.clock.monotonicMs();
      where[d] = next;
    };
    const auto ownersList = [&] {
      std::map<uint32_t, int> want, have;
      for (const auto& b : bans) want[b.second]++;
      for (const auto& b : names) want[~b.second]++;
      DeviceStatus why;
      const auto b = n.store->completeBans(why), m = n.store->completeNames(why);
      for (size_t i = 0; i < b->bans(); i++) have[b->ban(i).madeFor]++;
      for (size_t i = 0; i < m->named(); i++) have[~m->name(i).madeFor]++;
      TEST_ASSERT_TRUE_MESSAGE(want == have, n.all().c_str());
    };
    for (uint8_t d = 0; d < kDevices; d++) {
      where[d] = before[d] = ip(static_cast<uint8_t>(20 + d));
      ask(d);
    }
    for (int step = 0; step < 250; step++) {
      const uint8_t d = static_cast<uint8_t>(chance(kDevices));
      const uint32_t what = chance(12);
      n.wait(DeviceStore::kRecheckMs + chance(4) * chance(20 * 60 * 1000));
      if (what < 2) {
        if (d >= kOwn) behindInTurns();
        ask(d);
        if (what == 0) {
          bool now;
          TEST_ASSERT_TRUE(n.store->toggleBan(at(where[d]), now) == DeviceStatus::kOk);
          TEST_ASSERT_EQUAL(!bans.count(d), now);
          if (now)
            bans[d] = where[d];
          else
            bans.erase(d);
        } else {
          TEST_ASSERT_TRUE(n.name(at(where[d]), "n") == DeviceStatus::kOk);
          names.emplace(d, where[d]);  // a new name for the same device keeps the address
        }
      } else if (what < 5 && d < kOwn) {
        const uint8_t e = static_cast<uint8_t>(chance(kOwn));
        // Back again, but not back and forth: that is what a repeater looks like.
        const bool back =
            chance(3) == 0 && n.clock.monotonicMs() - movedMs[d] > ClientDirectory::kSharedWindowMs;
        if (chance(3) == 0 && e != d &&
            n.clock.monotonicMs() - movedMs[d] > ClientDirectory::kSharedWindowMs &&
            n.clock.monotonicMs() - movedMs[e] > ClientDirectory::kSharedWindowMs && !like(d, where[e]) &&
            !like(e, where[d])) {
          const uint32_t old = where[d];
          move(d, where[e]);
          move(e, old);
          TEST_ASSERT_EQUAL_MESSAGE(bans.count(e) != 0, ask(e), n.all().c_str());
          movedMs[e] = movedMs[d] = n.clock.monotonicMs();
        } else {
          uint32_t next = back ? before[d] : ip(static_cast<uint8_t>(40 + chance(200)));
          if (!back && next == before[d]) next = where[d];
          for (uint32_t w : where)
            if (w == next) next = where[d];
          if (next != where[d] && !like(d, next)) move(d, next);
          if (back) movedMs[d] = n.clock.monotonicMs();
        }
      } else if (what == 5) {
        n.store->saveLearned();
      } else if (what == 6 && chance(5) == 0) {
        n.boot();
      } else if (what == 7 && chance(5) == 0) {
        n.wait(30 * kHour);
      } else if (what == 8) {
        behindInTurns();
      }
      const bool banned = ask(d);
      if (d < kOwn) TEST_ASSERT_EQUAL_MESSAGE(bans.count(d) != 0, banned, n.all().c_str());
      ownersList();
    }
  }
}

static void test_a_refused_answer_moves_its_query_to_the_blocked_ones() {
  Net n;
  const uint32_t a = ip(20);
  n.ask(a, 1);
  n.ask(a, 1);
  n.store->recordRefused(a);
  TEST_ASSERT_EQUAL(1, n.store->totalAllowed());
  TEST_ASSERT_EQUAL(1, n.store->totalBlocked());
  clients::DeviceView d;
  TEST_ASSERT_TRUE(n.store->describe(a, d));
  TEST_ASSERT_EQUAL(1, d.allowed);
  TEST_ASSERT_EQUAL(1, d.blocked);
  n.store->recordRefused(ip(21));  // its entry is gone meanwhile: no new one, the sum stays right
  TEST_ASSERT_EQUAL(0, n.store->totalAllowed());
  TEST_ASSERT_EQUAL(2, n.store->totalBlocked());
  TEST_ASSERT_FALSE(n.store->describe(ip(21), d));
}

int main() {
  UNITY_BEGIN();
  RUN_TEST(test_names);
  RUN_TEST(test_names_that_look_like_others);
  RUN_TEST(test_a_saved_name_is_read_without_what_is_not_allowed_any_more);
  RUN_TEST(test_macs_types_and_addresses);
  RUN_TEST(test_a_banned_device_is_blocked_at_its_new_address_from_the_first_lookup);
  RUN_TEST(test_an_address_taken_over_is_free_at_once_or_after_two_seconds);
  RUN_TEST(test_two_devices_swap_their_addresses);
  RUN_TEST(test_a_mac_learned_late);
  RUN_TEST(test_behind_a_router_the_address_counts);
  RUN_TEST(test_the_arp_table_is_not_read_for_every_lookup);
  RUN_TEST(test_a_ban_and_a_name_by_address_move_to_the_mac_without_a_duplicate);
  RUN_TEST(test_a_repeater_keeps_the_ban_on_the_address_it_was_made_for);
  RUN_TEST(test_a_ban_comes_back_from_the_device_that_had_it_for_hours);
  RUN_TEST(test_devices_that_ask_seldom_behind_a_repeater);
  RUN_TEST(test_many_devices_that_take_turns);
  RUN_TEST(test_sharing_ends_after_a_day_with_one_address);
  RUN_TEST(test_sharing_goes_on_while_the_banned_device_is_off);
  RUN_TEST(test_sharing_ends_by_the_ban_whatever_the_name_was_made_for);
  RUN_TEST(test_the_same_round_trip_twice_in_a_day);
  RUN_TEST(test_two_devices_that_fight_for_an_address_are_not_a_repeater);
  RUN_TEST(test_address_changes_are_not_a_repeater);
  RUN_TEST(test_a_shared_ban_holds_at_its_address_whatever_mac_is_there);
  RUN_TEST(test_a_shared_entry_that_has_no_address_gets_the_first);
  RUN_TEST(test_two_bans_of_v0_10_0_behind_one_repeater_both_stay);
  RUN_TEST(test_a_name_does_not_go_to_a_stranger_after_a_rollback);
  RUN_TEST(test_a_device_without_a_mac_is_not_taken_for_an_absent_one);
  RUN_TEST(test_the_last_address_of_a_device_that_is_elsewhere_says_nothing);
  RUN_TEST(test_which_entry_an_edit_changes);
  RUN_TEST(test_a_ban_by_address_does_not_take_a_shared_mac);
  RUN_TEST(test_a_new_name_keeps_the_address_and_only_its_own_type);
  RUN_TEST(test_a_ban_while_the_file_was_unreadable_is_added);
  RUN_TEST(test_a_new_address_is_noted_after_an_hour);
  RUN_TEST(test_a_ban_for_a_device_whose_address_was_taken);
  RUN_TEST(test_no_ban_for_the_board_itself);
  RUN_TEST(test_a_device_that_changes_its_address_now_and_then_is_not_shared);
  RUN_TEST(test_names_follow_and_can_be_removed);
  RUN_TEST(test_a_list_entry_shows_no_address_that_somebody_else_has);
  RUN_TEST(test_saved_names_with_hidden_characters_are_kept_without_them);
  RUN_TEST(test_the_log_filter_knows_former_addresses);
  RUN_TEST(test_full_lists);
  RUN_TEST(test_the_longest_lists_fit_their_files);
  RUN_TEST(test_no_name_can_break_the_file);
  RUN_TEST(test_damaged_lines_are_skipped);
  RUN_TEST(test_which_lines_make_the_bans_incomplete);
  RUN_TEST(test_a_rollback_to_v0_10_0_and_back);
  RUN_TEST(test_a_ban_leaves_an_address_that_went_to_somebody_else);
  RUN_TEST(test_a_swap_is_in_the_file_before_it_is_settled);
  RUN_TEST(test_unreadable_files_are_not_saved_over);
  RUN_TEST(test_starting_again_without_what_cannot_be_read);
  RUN_TEST(test_starting_again_finds_a_file_that_can_be_read_after_all);
  RUN_TEST(test_starting_again_keeps_the_read_that_got_further);
  RUN_TEST(test_starting_again_after_a_boot_without_memory);
  RUN_TEST(test_bans_that_could_be_read_hold_while_the_file_is_damaged);
  RUN_TEST(test_a_ban_without_its_mac_does_not_move_while_bans_are_missing);
  RUN_TEST(test_bans_by_address_are_tied_again_once_nothing_is_missing);
  RUN_TEST(test_a_device_seen_before_the_reset_is_tied_after_it);
  RUN_TEST(test_a_line_cut_short_bans_nobody_else);
  RUN_TEST(test_without_memory_bans_count_as_incomplete);
  RUN_TEST(test_without_a_file_system_bans_and_names_count_as_not_loaded);
  RUN_TEST(test_failed_saves_change_nothing);
  RUN_TEST(test_no_memory_at_boot);
  RUN_TEST(test_what_is_found_out_is_saved_seldom);
  RUN_TEST(test_import_replaces_one_part);
  RUN_TEST(test_the_directory_forgets_the_one_not_seen_for_longest);
  RUN_TEST(test_a_refused_answer_moves_its_query_to_the_blocked_ones);
  RUN_TEST(test_random_networks);
  return UNITY_END();
}
