// Profiles and the devices on the network together: which limits a lookup gets, whatever address
// its device has, as in the firmware (clients::DeviceStore asks family::ProfileStore).

#include <unity.h>

#include <map>
#include <memory>

#include "clients/device_store.h"
#include "fakes/capturing_logger.h"
#include "fakes/fake_clock.h"
#include "fakes/heap_memory.h"
#include "fakes/mem_file_system.h"
#include "family/profile_store.h"
#include "family_tests.h"
#include "help/list_pause.h"

using clients::DeviceStore;
using family::ProfileStore;
using family::Status;

namespace {

constexpr uint64_t kHour = 3600 * 1000;
constexpr const char* kFile = "/profiles.txt";

struct CheckedLock final : hal::ILock {
  void lock() override {
    TEST_ASSERT_FALSE(held);
    held = true;
  }
  void unlock() override { held = false; }
  bool held = false;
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

struct Home {
  MemFileSystem fs;
  CheckedLock deviceLock, profileLock;
  Arp arp;
  CapturingLogger log;
  FakeClock clock;
  std::unique_ptr<ProfileStore> profiles;
  std::unique_ptr<DeviceStore> devices;
  int writes = 0;
  uint8_t kids = 0, guests = 0;

  Home() {
    clock.setSynced(true);
    clock.setLocal(2026, 1, 2, 12, 0);
    boot();
    fs.onWrite = [this] {
      TEST_ASSERT_FALSE_MESSAGE(deviceLock.held || profileLock.held, "flash written under a DNS lock");
      writes++;
    };
    ASSERT_SAME(Status::kOk, profiles->put(profile("Kids"), kids));
    ASSERT_SAME(Status::kOk, profiles->put(profile("Guests"), guests));
  }
  void boot() {
    devices.reset();
    profiles.reset(new ProfileStore(fs, {}, HeapMemory::get(), profileLock, log, clock));
    profiles->begin();
    devices.reset(new DeviceStore(fs, {}, HeapMemory::get(), deviceLock, arp, log, clock));
    devices->begin(nullptr, profiles.get());
  }
  // One lookup from 192.168.1.<at> by the device with this MAC (0: not known). Its profile.
  uint8_t ask(int at, uint8_t mac) {
    const uint32_t ip = ipOf("192.168.1." + std::to_string(at));
    if (mac)
      arp.table[ip] = mac;
    else
      arp.table.erase(ip);
    return again(at);
  }
  uint8_t again(int at) {
    const uint32_t ip = ipOf("192.168.1." + std::to_string(at));
    uint8_t p = 99;
    devices->checkBanned(ip, &p);
    TEST_ASSERT_EQUAL(p, devices->profileOf(ip));
    clients::DeviceView v;
    devices->describe(ip, v);
    TEST_ASSERT_EQUAL(p, v.profile);
    return p;
  }
  // What the dashboard does with an address or MAC.
  void choose(uint8_t id, const std::string& device) {
    clients::DeviceKey k;
    TEST_ASSERT_TRUE(devices->identify(key(device), k) == clients::DeviceStatus::kOk);
    ASSERT_SAME(Status::kOk, profiles->assign(id, k));
  }
  void wait(uint64_t ms) {
    clock.advanceMs(ms);
    profiles->tick();
    devices->saveLearned();
    profiles->learn(*devices);
  }
  std::string file() {
    const MemFileSystem::Bytes* b = fs.get(kFile);
    return std::string(b->begin(), b->end());
  }
  bool fileHas(const char* line) { return file().find(line) != std::string::npos; }
};

void test_limits_follow_a_device_and_leave_the_address() {
  Home h;
  TEST_ASSERT_EQUAL(0, h.ask(20, 1));
  h.choose(h.kids, "192.168.1.20");
  TEST_ASSERT_EQUAL(h.kids, h.again(20));                                          // from the next lookup on
  TEST_ASSERT_TRUE(h.fileHas("02:00:00:00:00:01 192.168.1.20 192.168.1.20 -\n"));  // by MAC at once
  h.wait(3000);
  TEST_ASSERT_EQUAL(h.kids, h.ask(33, 1));
  TEST_ASSERT_EQUAL(0, h.ask(20, 2));  // somebody else has its old address
  // Never seen: by the address it had last, until its MAC is there.
  h.wait(2 * kHour);
  TEST_ASSERT_EQUAL(h.kids, h.ask(33, 1));
  h.wait(ProfileStore::kSaveMovesMs);
  h.boot();
  TEST_ASSERT_EQUAL(h.kids, h.ask(33, 0));
  h.wait(300);
  TEST_ASSERT_EQUAL(0, h.ask(33, 3));
  TEST_ASSERT_EQUAL(h.kids, h.ask(40, 1));
  // An unknown device at the last address of one that is elsewhere now.
  TEST_ASSERT_EQUAL(0, h.ask(41, 0));
  h.choose(0, "02:00:00:00:00:01");
  TEST_ASSERT_EQUAL(0, h.again(40));
}

void test_a_profile_that_is_removed_or_changed_while_devices_use_it() {
  Home h;
  h.ask(20, 1);
  h.choose(h.kids, "192.168.1.20");
  TEST_ASSERT_EQUAL(h.kids, h.again(20));
  size_t n = 0;
  ASSERT_SAME(Status::kOk, h.profiles->remove(h.kids, n));
  TEST_ASSERT_EQUAL(1, n);
  TEST_ASSERT_EQUAL(0, h.again(20));  // at once, without a new look at the ARP table
  uint8_t next;
  ASSERT_SAME(Status::kOk, h.profiles->put(profile("Next"), next));
  TEST_ASSERT_EQUAL(h.kids, next);    // the number is used again ...
  TEST_ASSERT_EQUAL(0, h.again(20));  // ... but not for the old devices
}

void test_only_the_chosen_device_behind_a_repeater_keeps_its_limits() {
  Home h;
  h.ask(20, 9);
  h.choose(h.kids, "192.168.1.20");
  for (int i = 0; i < 3; i++) {  // the second one inherits them until both have taken turns
    h.wait(3000);
    h.ask(i % 2 ? 20 : 21, 9);
  }
  for (int i = 0; i < 5; i++) {
    h.wait(3000);
    TEST_ASSERT_EQUAL(h.kids, h.ask(20, 9));
    TEST_ASSERT_EQUAL(0, h.ask(21, 9));
  }
  clients::DeviceKey k;
  TEST_ASSERT_TRUE(h.devices->identify(key("02:00:00:00:00:09"), k) == clients::DeviceStatus::kShared);
  h.choose(h.guests, "192.168.1.21");
  TEST_ASSERT_EQUAL(h.guests, h.again(21));
  TEST_ASSERT_EQUAL(h.kids, h.again(20));
  // Remembered over a restart, whoever asks first.
  h.wait(ProfileStore::kSaveMovesMs);
  TEST_ASSERT_TRUE(h.fileHas("192.168.1.20 shared\n"));
  h.boot();
  TEST_ASSERT_EQUAL(0, h.ask(22, 9));
  TEST_ASSERT_EQUAL(h.guests, h.ask(21, 9));
  TEST_ASSERT_EQUAL(h.kids, h.ask(20, 9));
  // The other one alone for days doesn't inherit the limits, and the first one keeps them.
  h.choose(0, "192.168.1.21");
  for (int i = 0; i < 60; i++) {
    h.wait(kHour);
    TEST_ASSERT_EQUAL(0, h.ask(21, 9));
  }
  TEST_ASSERT_EQUAL(h.kids, h.ask(20, 9));
  // Only that one for more than a day: one device again, which may move.
  for (int i = 0; i < 27; i++) {
    h.wait(kHour);
    TEST_ASSERT_EQUAL(h.kids, h.ask(20, 9));
  }
  h.wait(kHour);
  TEST_ASSERT_FALSE(h.fileHas("shared"));
  TEST_ASSERT_EQUAL(h.kids, h.ask(50, 9));
}

void test_what_is_found_out_is_saved_seldom() {
  Home h;
  h.choose(h.kids, "192.168.1.20");  // never seen
  TEST_ASSERT_TRUE(h.fileHas("d 1 - 192.168.1.20 192.168.1.20 -\n"));
  h.writes = 0;
  h.ask(30, 3);  // has no profile
  h.wait(5000);
  TEST_ASSERT_EQUAL(0, h.writes);
  h.fs.failOpenWrite = true;
  TEST_ASSERT_EQUAL(h.kids, h.ask(20, 1));
  h.wait(5000);
  TEST_ASSERT_EQUAL(0, h.writes);
  h.fs.failOpenWrite = false;
  h.wait(5000);
  TEST_ASSERT_FALSE(h.fileHas("02:00:00:00:00:01"));  // not again right away
  h.wait(60000);
  TEST_ASSERT_TRUE(h.fileHas("02:00:00:00:00:01"));
  // A device that changes its address again and again: the limits follow at once, one write an hour.
  h.writes = 0;
  for (int i = 0; i < 400; i++) {
    h.wait(60000);
    TEST_ASSERT_EQUAL(h.kids, h.ask(21 + i % 100, 1));
  }
  TEST_ASSERT_LESS_OR_EQUAL(7, h.writes);
  // Where it stays is noted after an hour, and saved with an edit, or an hour after the last save.
  TEST_ASSERT_EQUAL(h.kids, h.ask(180, 1));
  h.wait(kHour - 5000);
  h.choose(h.guests, "192.168.1.198");
  h.wait(5000);
  TEST_ASSERT_EQUAL(h.kids, h.ask(180, 1));
  h.wait(5000);
  TEST_ASSERT_FALSE(h.fileHas("192.168.1.180"));
  h.writes = 0;
  h.choose(h.guests, "192.168.1.199");
  TEST_ASSERT_TRUE(h.fileHas("02:00:00:00:00:01 192.168.1.180 "));
  TEST_ASSERT_EQUAL(1, h.writes);
  // Two that fight for an address, and one that is in two places at once.
  h.writes = 0;
  for (int i = 0; i < 4800; i++) {
    h.wait(3000);
    h.ask(20, i % 2 ? 1 : 4);
    h.ask(i % 2 ? 21 : 22, 1);
  }
  TEST_ASSERT_LESS_OR_EQUAL(5, h.writes);  // 4 h
  h.writes = 0;
  for (int i = 0; i < 100; i++) h.wait(kHour);
  TEST_ASSERT_LESS_OR_EQUAL(1, h.writes);
  // A file that can't be read is left alone.
  h.fs.failReadPath = kFile;
  h.boot();
  h.writes = 0;
  h.ask(20, 1);
  h.wait(kHour);
  TEST_ASSERT_EQUAL(0, h.writes);
}

// A board that never had a profile: the same files, and the same answers, as without this feature.
void test_a_board_without_profiles_is_as_before() {
  std::map<std::string, std::string> files[2];
  for (const bool with : {false, true}) {
    MemFileSystem fs;
    CheckedLock deviceLock, profileLock;
    Arp arp;
    CapturingLogger log;
    FakeClock clock;
    clock.setSynced(true);
    clock.setLocal(2026, 1, 2, 12, 0);
    ProfileStore profiles(fs, {}, HeapMemory::get(), profileLock, log, clock);
    TEST_ASSERT_TRUE(profiles.begin("s3adblock"));
    TEST_ASSERT_FALSE(profiles.incomplete());
    DeviceStore devices(fs, {}, HeapMemory::get(), deviceLock, arp, log, clock);
    devices.begin(nullptr, with ? &profiles : nullptr);
    const uint32_t a = ipOf("192.168.1.20"), b = ipOf("192.168.1.21"), c = ipOf("192.168.1.22");
    arp.table = {{a, 1}, {b, 2}, {c, 2}};  // the last two behind a repeater
    bool banned;
    for (int i = 0; i < 200; i++) {
      for (const uint32_t ip : {a, b, c}) {
        uint8_t p = 99;
        TEST_ASSERT_EQUAL(i > 5 && ip == a, devices.checkBanned(ip, &p));
        TEST_ASSERT_EQUAL(0, p);
      }
      if (i == 5)
        TEST_ASSERT_TRUE(devices.toggleBan(key("192.168.1.20"), banned) == clients::DeviceStatus::kOk);
      clock.advanceMs(20 * 60 * 1000);
      profiles.tick();
      devices.saveLearned();
      profiles.learn(devices);
    }
    for (const char* f : {"/bans.txt", "/banned.txt", "/devices.txt", kFile})
      if (const MemFileSystem::Bytes* bytes = fs.get(f)) files[with][f].assign(bytes->begin(), bytes->end());
  }
  TEST_ASSERT_TRUE(files[0] == files[1]);
  TEST_ASSERT_EQUAL(0, files[1].count(kFile));
  TEST_ASSERT_GREATER_THAN(0, files[1].size());
}

void test_devices_as_the_page_names_them() {
  Home h;
  h.ask(20, 1);
  clients::DeviceKey d[] = {key("192.168.1.20"), key("02:00:00:00:00:01"), key("192.168.1.77")};
  ASSERT_SAME(Status::kOk, h.profiles->identify(*h.devices, d, 3));
  TEST_ASSERT_TRUE(d[0].hasMac && d[0].sameMac(d[1]) && d[1].ip == d[0].ip);
  TEST_ASSERT_FALSE(d[2].hasMac);  // never seen: stays as it is
  // Two devices behind a repeater: its MAC doesn't say which, unless a profile has it already.
  for (int i = 0; i < 4; i++) {
    h.ask(i % 2 ? 30 : 31, 5);
    h.wait(3000);
  }
  clients::DeviceKey both = key("02:00:00:00:00:05");
  ASSERT_SAME(Status::kSharedDevice, h.profiles->identify(*h.devices, &both, 1));
  ASSERT_SAME(Status::kOk, h.profiles->assign(h.kids, both));
  ASSERT_SAME(Status::kOk, h.profiles->identify(*h.devices, &both, 1));
  TEST_ASSERT_EQUAL(0, both.ip);
  // An entry for one address of that MAC is not one for the MAC.
  h.choose(0, "192.168.1.30");
  h.choose(0, "192.168.1.31");
  ASSERT_SAME(Status::kOk, h.profiles->assign(0, both));
  h.choose(h.kids, "192.168.1.30");
  both = key("02:00:00:00:00:05");
  ASSERT_SAME(Status::kSharedDevice, h.profiles->identify(*h.devices, &both, 1));
}

// A settings file can have the MAC of a repeater from the time when only one device was behind it.
void test_an_import_with_a_mac_that_devices_share() {
  Home h;
  for (int i = 0; i < 4; i++) {
    h.ask(i % 2 ? 30 : 31, 5);
    h.ask(20, 1);
    h.wait(3000);
  }
  const family::ProfileTablePtr t = family::makeProfileTable(HeapMemory::get());
  uint8_t id;
  t->put(profile("Kids"), id);
  t->assign(id, key("02:00:00:00:00:01"));
  t->assign(id, key("192.168.1.30"));  // says which one
  const uint8_t repeater[6] = {2, 0, 0, 0, 0, 5};
  t->assign(id, seenAt(repeater, "192.168.1.31", true));  // so does this, though it has the MAC
  t->assign(id, key("02:00:00:00:00:77"));
  char first[clients::kMacText] = "";
  TEST_ASSERT_EQUAL(0, family::sharedMacs(*t, *h.devices, first));
  TEST_ASSERT_EQUAL_STRING("", first);
  t->assign(id, key("02:00:00:00:00:05"));
  TEST_ASSERT_EQUAL(1, family::sharedMacs(*t, *h.devices, first));
  TEST_ASSERT_EQUAL_STRING("02:00:00:00:00:05", first);
}

// The device store keeps the profile per client until the generation changes.
void test_what_is_learned_counts_for_clients_that_are_known() {
  Home h;
  h.choose(h.kids, "192.168.1.20");  // never seen
  uint32_t before = h.profiles->generation();
  h.wait(3000);
  TEST_ASSERT_EQUAL(before, h.profiles->generation());  // nothing new
  h.ask(20, 1);
  h.profiles->learn(*h.devices);
  TEST_ASSERT_NOT_EQUAL(before, h.profiles->generation());
  before = h.profiles->generation();
  h.profiles->learn(*h.devices);
  TEST_ASSERT_EQUAL(before, h.profiles->generation());
}

// A restart at 23:00: the bedtime goes on as soon as the time is known, and not before.
void test_a_restart_in_the_middle_of_a_bedtime() {
  Home h;
  family::Profile p = profile("Kids");
  p.id = h.kids;
  p.addBedtime({0x7F, 21 * 60, 7 * 60});
  uint8_t id;
  ASSERT_SAME(Status::kOk, h.profiles->put(p, id));
  h.ask(20, 1);
  h.choose(h.kids, "192.168.1.20");
  h.clock.setLocal(2026, 1, 2, 23, 0);
  h.clock.setSynced(false);
  h.boot();
  const auto ask = [&] {
    dns::Query q;
    dns::RewriteAnswer rw;
    dns::makeSelfQuery("example.com", dns::kTypeA, q);
    return h.profiles->decide(h.ask(20, 1), q, rw);
  };
  ASSERT_SAME(dns::FamilyStep::kNone, ask());
  h.clock.setSynced(true);
  h.wait(2000);
  ASSERT_SAME(dns::FamilyStep::kPaused, ask());
  h.clock.setLocal(2026, 1, 3, 7, 0);
  h.wait(2000);
  ASSERT_SAME(dns::FamilyStep::kNone, ask());
}

// ---- The pause on the help page: asked again at every lookup

struct Lock final : hal::ILock {
  void lock() override {}
  void unlock() override {}
};

struct HelpHome : Home {
  Lock lock;
  help::HelpDesk desk{clock, lock};
  HelpHome() { desk.setOn(true); }
  static uint32_t ip(int at) { return ipOf("192.168.1." + std::to_string(at)); }
  help::PauseResult pause(int at) {  // as the page, without its own checks
    help::Visitor v;
    devices->whoIs(ip(at), v.key);
    uint32_t wait;
    return desk.pause(v, wait);
  }
  bool paused(int at) { return help::listPaused(desk, *devices, *profiles, ip(at), again(at)) > 0; }
  void mayPause(bool yes) {
    family::Profile p = profile("Kids");
    p.id = kids;
    p.helpPause = yes;
    ASSERT_SAME(Status::kOk, profiles->put(p, kids));
  }
};

void test_a_pause_asks_the_profile_at_every_lookup() {
  HelpHome h;
  h.ask(20, 1);
  h.pause(20);
  TEST_ASSERT_TRUE(h.paused(20));
  h.choose(h.kids, "192.168.1.20");  // allows none
  TEST_ASSERT_FALSE(h.paused(20));
  h.mayPause(true);
  TEST_ASSERT_TRUE(h.paused(20));
  h.mayPause(false);
  TEST_ASSERT_FALSE(h.paused(20));
}

// A child's tablet at a new address, before anybody knows that it is the tablet.
void test_a_device_that_is_not_recognised_yet_has_no_pause() {
  using Known = DeviceStore::Known;
  HelpHome h;
  h.ask(20, 1);
  h.choose(h.kids, "192.168.1.20");
  clients::DeviceKey k;
  ASSERT_SAME(Known::kUnseen, h.devices->whoIs(HelpHome::ip(40), k));
  TEST_ASSERT_EQUAL(0, h.ask(40, 0));
  ASSERT_SAME(Known::kNotYet, h.devices->whoIs(HelpHome::ip(40), k));
  h.pause(40);
  TEST_ASSERT_FALSE(h.paused(40));
  h.clock.advanceMs(DeviceStore::kRetryMs);
  TEST_ASSERT_EQUAL(h.kids, h.ask(40, 1));
  ASSERT_SAME(Known::kYes, h.devices->whoIs(HelpHome::ip(40), k));
  TEST_ASSERT_FALSE(h.paused(40));
}

void test_behind_another_router_a_pause_goes_by_address() {
  HelpHome h;
  for (int i = 0; i < DeviceStore::kQuickTries; i++) {
    h.ask(50, 0);
    h.clock.advanceMs(DeviceStore::kRetryMs);
  }
  h.pause(50);
  TEST_ASSERT_TRUE(h.paused(50));
  // Now a device of this network has the address: the pause wasn't its own.
  h.clock.advanceMs(DeviceStore::kRecheckMs);
  h.ask(50, 7);
  TEST_ASSERT_FALSE(h.paused(50));
}

void test_a_pause_goes_along_and_not_to_the_next_device() {
  HelpHome h;
  h.ask(20, 1);
  h.pause(20);
  TEST_ASSERT_EQUAL(0, h.ask(33, 1));
  TEST_ASSERT_TRUE(h.paused(33));
  h.clock.advanceMs(DeviceStore::kRecheckMs);
  h.ask(20, 2);
  TEST_ASSERT_FALSE(h.paused(20));
}

void test_no_pause_while_limits_may_be_missing() {
  HelpHome h;
  const std::string damaged = "profiles 1\nnonsense\n";
  h.fs.put(kFile, MemFileSystem::Bytes(damaged.begin(), damaged.end()));
  h.boot();
  TEST_ASSERT_TRUE(h.profiles->incomplete());
  h.ask(20, 1);
  h.pause(20);
  TEST_ASSERT_FALSE(h.paused(20));
}

}  // namespace

void runNetworkTests() {
  RUN_TEST(test_limits_follow_a_device_and_leave_the_address);
  RUN_TEST(test_a_profile_that_is_removed_or_changed_while_devices_use_it);
  RUN_TEST(test_only_the_chosen_device_behind_a_repeater_keeps_its_limits);
  RUN_TEST(test_what_is_found_out_is_saved_seldom);
  RUN_TEST(test_a_board_without_profiles_is_as_before);
  RUN_TEST(test_devices_as_the_page_names_them);
  RUN_TEST(test_an_import_with_a_mac_that_devices_share);
  RUN_TEST(test_what_is_learned_counts_for_clients_that_are_known);
  RUN_TEST(test_a_restart_in_the_middle_of_a_bedtime);
  RUN_TEST(test_a_pause_asks_the_profile_at_every_lookup);
  RUN_TEST(test_a_device_that_is_not_recognised_yet_has_no_pause);
  RUN_TEST(test_behind_another_router_a_pause_goes_by_address);
  RUN_TEST(test_a_pause_goes_along_and_not_to_the_next_device);
  RUN_TEST(test_no_pause_while_limits_may_be_missing);
}
