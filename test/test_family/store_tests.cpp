// The profiles on a device: saved before they apply, damaged files, and time passing.

#include <unity.h>

#include <memory>
#include <mutex>
#include <string>

#include "fakes/capturing_logger.h"
#include "fakes/fake_clock.h"
#include "fakes/heap_memory.h"
#include "fakes/mem_file_system.h"
#include "family/profile_store.h"
#include "family_tests.h"

using dns::FamilyStep;
using family::Profile;
using family::ProfileStore;
using family::Status;
using StartAgain = ProfileStore::StartAgain;

namespace {

struct Lock final : hal::ILock {
  std::mutex m;
  void lock() override { m.lock(); }
  void unlock() override { m.unlock(); }
};

const uint8_t kMac[6] = {0x02, 0, 0, 0, 0, 0x0A};
constexpr const char* kFile = "/profiles.txt";

struct Board {
  MemFileSystem fs;
  Lock lock;
  CapturingLogger log;
  FakeClock clock;
  std::unique_ptr<ProfileStore> store;

  Board() {
    clock.setSynced(true);
    clock.setLocal(2026, 1, 2, 20, 0);  // a Friday
    restart();
  }
  bool restart() {
    store.reset(new ProfileStore(fs, {}, HeapMemory::get(), lock, log, clock));
    return store->begin();
  }
  uint8_t add(const Profile& p) {
    uint8_t id = 0;
    ASSERT_SAME(Status::kOk, store->put(p, id));
    return id;
  }
  FamilyStep ask(uint8_t id, family::Explained* e = nullptr) {
    dns::Query q;
    dns::RewriteAnswer rw;
    dns::makeSelfQuery("example.com", dns::kTypeA, q);
    return e ? store->explain(id, q, rw, *e) : store->decide(id, q, rw);
  }
  void pass(uint64_t seconds) {
    clock.advanceSeconds(seconds);
    store->tick();
  }
  std::string file() {
    const MemFileSystem::Bytes* b = fs.get(kFile);
    return b ? std::string(b->begin(), b->end()) : "";
  }
};

Profile kids() {
  Profile p = profile("Kids");
  p.addBedtime({0x7F, 21 * 60, 7 * 60});
  return p;
}

void test_bedtimes_start_and_end_by_themselves() {
  Board b;
  const uint8_t id = b.add(kids());
  b.pass(3599);
  ASSERT_SAME(FamilyStep::kNone, b.ask(id));
  b.pass(1);
  ASSERT_SAME(FamilyStep::kPaused, b.ask(id));
  ASSERT_SAME(FamilyStep::kNone, b.ask(0));  // "Everyone"
  family::Explained e;
  ASSERT_SAME(FamilyStep::kPaused, b.ask(id, &e));
  TEST_ASSERT_EQUAL_STRING("Kids", e.profile);
  TEST_ASSERT_EQUAL_INT64(b.clock.unixTime() + 10 * 3600, e.closure.until);
  TEST_ASSERT_EQUAL_STRING("07:00", e.closure.untilText);
  for (int m = 0; m < 599; m++) {
    b.pass(60);
    ASSERT_SAME(FamilyStep::kPaused, b.ask(id));
  }
  b.pass(60);
  ASSERT_SAME(FamilyStep::kNone, b.ask(id));
  // The clock is set back, and another time zone.
  b.clock.setLocal(2026, 1, 2, 23, 0);
  b.store->tick();
  ASSERT_SAME(FamilyStep::kPaused, b.ask(id));
  b.clock.setUtcOffset(-5 * 3600);
  b.store->tick(true);
  ASSERT_SAME(FamilyStep::kNone, b.ask(id));
}

void test_without_the_time_the_internet_stays_on() {
  Board b;
  const uint8_t id = b.add(kids());
  b.clock.setLocal(2026, 1, 2, 23, 0);
  b.clock.setSynced(false);
  b.restart();
  ASSERT_SAME(FamilyStep::kNone, b.ask(id));
  ASSERT_SAME(Status::kNoClock, b.store->pause(id, 30));
  ASSERT_SAME(Status::kOk, b.store->pause(id, ProfileStore::kUntilResumed));
  b.restart();
  ASSERT_SAME(FamilyStep::kPaused, b.ask(id));  // this one needs no clock
  ASSERT_SAME(Status::kOk, b.store->pause(id, 0));
  b.store->tick();
  ASSERT_SAME(FamilyStep::kNone, b.ask(id));
  b.clock.setSynced(true);
  b.store->tick();
  ASSERT_SAME(FamilyStep::kPaused, b.ask(id));  // the bedtime
}

void test_pauses() {
  Board b;
  const uint8_t id = b.add(profile("Kids"));
  ASSERT_SAME(Status::kBadPause, b.store->pause(id, ProfileStore::kMaxPauseMinutes + 1));
  ASSERT_SAME(Status::kNotFound, b.store->pause(5, 30));
  ASSERT_SAME(Status::kOk, b.store->pause(id, 30));
  ASSERT_SAME(FamilyStep::kPaused, b.ask(id));
  // Profile and devices are one step.
  const family::Device d = device("02:00:00:00:00:0a", 0);
  Profile withDevice = profile("Kids");
  withDevice.id = id;
  uint8_t same;
  ASSERT_SAME(Status::kOk, b.store->put(withDevice, same, &d, 1));
  TEST_ASSERT_EQUAL(id, b.store->profileOf(kMac, 0));
  ASSERT_SAME(FamilyStep::kPaused, b.ask(id));
  // An edit keeps it, and so does an import with a profile of this name.
  Profile p = profile("Kids");
  p.id = id;
  p.safeSearch = true;
  b.add(p);
  ASSERT_SAME(FamilyStep::kPaused, b.ask(id));
  const family::ProfileTablePtr t = family::makeProfileTable(HeapMemory::get());
  uint8_t guests, again;
  t->put(profile("Guests"), guests);
  t->put(profile("KIDS"), again);
  ASSERT_SAME(Status::kOk, b.store->replaceAll(*t));
  ASSERT_SAME(FamilyStep::kPaused, b.ask(again));
  ASSERT_SAME(FamilyStep::kNone, b.ask(guests));
  b.restart();
  b.pass(30 * 60 - 1);
  ASSERT_SAME(FamilyStep::kPaused, b.ask(again));
  b.pass(1);
  ASSERT_SAME(FamilyStep::kNone, b.ask(again));
}

void test_a_pause_and_a_bedtime_at_once() {
  Board b;
  const uint8_t id = b.add(kids());
  b.clock.setLocal(2026, 1, 2, 23, 0);
  const auto closed = [&](uint32_t minutes) {
    ASSERT_SAME(Status::kOk, b.store->pause(id, minutes));
    return b.store->closed(0);
  };
  using By = family::Closure::By;
  family::Closed c = closed(30);  // the bedtime lasts longer
  ASSERT_SAME(By::kBedtime, c.by);
  TEST_ASSERT_EQUAL_STRING("07:00", c.untilText);
  ASSERT_SAME(By::kPause, c.other.by);
  TEST_ASSERT_EQUAL_STRING("23:30", c.other.untilText);
  c = closed(3 * 24 * 60);
  ASSERT_SAME(By::kPause, c.by);
  TEST_ASSERT_EQUAL_STRING("Mon 23:00", c.untilText);
  ASSERT_SAME(By::kBedtime, c.other.by);
  c = closed(ProfileStore::kUntilResumed);
  ASSERT_SAME(By::kPause, c.by);
  TEST_ASSERT_EQUAL_STRING("", c.untilText);
  family::Explained e;
  e.skip = By::kPause;  // without the pause, the bedtime is still there
  ASSERT_SAME(FamilyStep::kPaused, b.ask(id, &e));
  ASSERT_SAME(family::Layer::kBedtime, e.trace.layer);
  TEST_ASSERT_EQUAL_STRING("07:00", e.closure.untilText);
}

void test_an_edit_that_cannot_be_saved_changes_nothing() {
  Board b;
  const uint8_t id = b.add(kids());
  b.store->assign(device("02:00:00:00:00:0a", id));
  const std::string before = b.file();
  const uint32_t gen = b.store->generation();
  uint8_t other;
  size_t n = 9;
  b.fs.failOpenWrite = true;
  ASSERT_SAME(Status::kNotSaved, b.store->put(profile("Guests"), other));
  ASSERT_SAME(Status::kNotSaved, b.store->remove(id, n));
  TEST_ASSERT_EQUAL(0, n);
  ASSERT_SAME(Status::kNotSaved, b.store->pause(id, 5));
  ASSERT_SAME(Status::kNotSaved, b.store->assign(device("02:00:00:00:00:0a", 0)));
  b.fs.failOpenWrite = false;
  HeapMemory::limit = HeapMemory::used + 1000;
  ASSERT_SAME(Status::kNoMemory, b.store->remove(id, n));
  HeapMemory::limit = HeapMemory::used + sizeof(family::ProfileTable) + 1000;
  ASSERT_SAME(Status::kNotSaved, b.store->remove(id, n));
  HeapMemory::reset();
  TEST_ASSERT_EQUAL(gen, b.store->generation());
  TEST_ASSERT_EQUAL(id, b.store->profileOf(kMac, 0));
  ASSERT_SAME(FamilyStep::kNone, b.ask(id));
  TEST_ASSERT_TRUE(before == b.file());
  ASSERT_SAME(Status::kOk, b.store->remove(id, n));
  TEST_ASSERT_EQUAL(1, n);
  TEST_ASSERT_NOT_EQUAL(gen, b.store->generation());
}

void test_a_damaged_file() {
  Board b;
  const uint8_t id = b.add(kids());
  b.add(profile("Guests"));
  const std::string whole = b.file();
  b.fs.shortReadPath = kFile;
  b.fs.shortReadAt = whole.find("Guests") + 3;
  b.clock.setLocal(2026, 1, 2, 23, 0);
  TEST_ASSERT_TRUE(b.restart());
  TEST_ASSERT_TRUE(b.store->incomplete());
  ASSERT_SAME(FamilyStep::kPaused, b.ask(id));  // what was read applies, without the half name
  uint8_t other;
  ASSERT_SAME(Status::kNotLoaded, b.store->put(profile("New"), other));
  Status why;
  TEST_ASSERT_EQUAL(1, b.store->copy(&why)->size());
  ASSERT_SAME(Status::kNotLoaded, why);
  TEST_ASSERT_TRUE(b.store->learn(kMac, ipOf("192.168.1.20")));
  TEST_ASSERT_TRUE(whole == b.file());
  // Readable again: the next edit has everything.
  b.fs.shortReadPath = "";
  TEST_ASSERT_EQUAL(3, b.add(profile("New")));
  TEST_ASSERT_FALSE(b.store->incomplete());
  ASSERT_SAME(StartAgain::kNotNeeded, b.store->startAgain());
  // An import replaces a file that can't be read.
  b.fs.failReadPath = kFile;
  b.restart();
  TEST_ASSERT_TRUE(b.store->incomplete());
  b.fs.failReadPath = "";
  ASSERT_SAME(StartAgain::kReadable, b.store->startAgain());
}

void test_no_memory_at_boot_limits_nobody_and_keeps_the_file() {
  Board b;
  const uint8_t id = b.add(kids());
  const std::string whole = b.file();
  b.store.reset();
  HeapMemory::limit = HeapMemory::used + 1000;
  TEST_ASSERT_FALSE(b.restart());
  ASSERT_SAME(FamilyStep::kNone, b.ask(id));
  TEST_ASSERT_EQUAL(0, b.store->profileOf(kMac, 0));
  uint8_t other;
  ASSERT_SAME(Status::kNoMemory, b.store->put(profile("New"), other));
  b.store->tick();
  // Room for the table, not for reading.
  b.store.reset();
  HeapMemory::limit = HeapMemory::used + sizeof(family::ProfileTable) + 1000;
  TEST_ASSERT_TRUE(b.restart());
  TEST_ASSERT_TRUE(b.store->incomplete());
  HeapMemory::reset();
  TEST_ASSERT_TRUE(whole == b.file());
  TEST_ASSERT_EQUAL(2, b.add(profile("New")));
}

void test_learning_devices_writes_only_news() {
  Board b;
  const uint8_t id = b.add(profile("Kids"));
  b.store->assign(device("192.168.1.20", id));
  int writes = 0;
  b.fs.onWrite = [&] { writes++; };
  TEST_ASSERT_TRUE(b.store->learn(kMac, ipOf("192.168.1.30")));  // has no profile
  TEST_ASSERT_EQUAL(0, writes);
  b.fs.failOpenWrite = true;
  TEST_ASSERT_FALSE(b.store->learn(kMac, ipOf("192.168.1.20")));
  b.fs.failOpenWrite = false;
  TEST_ASSERT_FALSE(b.store->learn(kMac, ipOf("192.168.1.20")));  // not again right away
  b.clock.advanceSeconds(61);
  TEST_ASSERT_TRUE(b.store->learn(kMac, ipOf("192.168.1.20")));
  TEST_ASSERT_GREATER_THAN(0, writes);
  writes = 0;
  for (int i = 0; i < 5; i++) TEST_ASSERT_TRUE(b.store->learn(kMac, ipOf("192.168.1.20")));
  TEST_ASSERT_EQUAL(0, writes);
  b.restart();
  TEST_ASSERT_EQUAL(id, b.store->profileOf(kMac, ipOf("192.168.1.77")));
}

}  // namespace

void runStoreTests() {
  RUN_TEST(test_bedtimes_start_and_end_by_themselves);
  RUN_TEST(test_without_the_time_the_internet_stays_on);
  RUN_TEST(test_pauses);
  RUN_TEST(test_a_pause_and_a_bedtime_at_once);
  RUN_TEST(test_an_edit_that_cannot_be_saved_changes_nothing);
  RUN_TEST(test_a_damaged_file);
  RUN_TEST(test_no_memory_at_boot_limits_nobody_and_keeps_the_file);
  RUN_TEST(test_learning_devices_writes_only_news);
}
