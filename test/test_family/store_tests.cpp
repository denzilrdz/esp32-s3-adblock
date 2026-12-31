// The profiles on a device: saved before they apply, damaged files, and time passing.

#include <unity.h>

#include <functional>
#include <memory>
#include <mutex>
#include <string>

#include "clients/device_store.h"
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

struct Arp final : hal::IArpTable {
  bool macOf(uint32_t, uint8_t (&)[6]) override { return false; }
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
    return store->begin("S3adblock");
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
  uint8_t profileOf(const uint8_t* mac) {
    clients::DeviceTie tie;
    return store->profileOf(seenAt(mac, "10.0.0.1"), tie);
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
  ASSERT_SAME(Status::kBadPause, b.store->pause(id, family::kMaxPauseMinutes + 1));
  ASSERT_SAME(Status::kNotFound, b.store->pause(5, 30));
  ASSERT_SAME(Status::kOk, b.store->pause(id, 30));
  ASSERT_SAME(FamilyStep::kPaused, b.ask(id));
  // For the answer to the page, without memory too.
  char name[clients::kMaxNameBytes + 1];
  family::Closure now;
  HeapMemory::limit = HeapMemory::used;
  TEST_ASSERT_TRUE(b.store->describe(id, name, now));
  HeapMemory::reset();
  TEST_ASSERT_EQUAL_STRING("Kids", name);
  ASSERT_SAME(family::Closure::By::kPause, now.by);
  TEST_ASSERT_EQUAL_STRING("20:30", now.untilText);
  Profile sleeps = kids();
  sleeps.setName("Guests", 6);
  const uint8_t second = b.add(sleeps);
  TEST_ASSERT_TRUE(b.store->describe(second, name, now));  // not the pause of the first one
  TEST_ASSERT_EQUAL_STRING("Guests", name);
  ASSERT_SAME(family::Closure::By::kNothing, now.by);
  ASSERT_SAME(Status::kOk, b.store->pause(second, ProfileStore::kUntilResumed));
  TEST_ASSERT_TRUE(b.store->describe(second, name, now));
  TEST_ASSERT_EQUAL_STRING("", now.untilText);
  TEST_ASSERT_TRUE(b.store->describe(id, name, now));
  TEST_ASSERT_EQUAL_STRING("20:30", now.untilText);
  size_t gone;
  ASSERT_SAME(Status::kOk, b.store->remove(second, gone));
  TEST_ASSERT_FALSE(b.store->describe(5, name, now));
  TEST_ASSERT_EQUAL_STRING("", name);
  ASSERT_SAME(family::Closure::By::kNothing, now.by);
  // Profile and devices are one step.
  const clients::DeviceKey d = key("02:00:00:00:00:0a");
  Profile withDevice = profile("Kids");
  withDevice.id = id;
  uint8_t same;
  ASSERT_SAME(Status::kOk, b.store->put(withDevice, same, &d, 1));
  TEST_ASSERT_EQUAL(id, b.profileOf(kMac));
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

void test_a_pause_survives_a_new_name() {
  Board b;
  const clients::DeviceKey d = key("02:00:00:00:00:0a"), other = key("02:00:00:00:00:0b");
  const auto import = [&](const char* name, const clients::DeviceKey& device) {
    const family::ProfileTablePtr t = family::makeProfileTable(HeapMemory::get());
    uint8_t id, guests;
    t->put(profile("Guests"), guests);
    t->put(profile(name), id);
    ASSERT_SAME(Status::kOk, t->assign(id, device));
    ASSERT_SAME(Status::kOk, b.store->replaceAll(*t));
    ASSERT_SAME(FamilyStep::kNone, b.ask(guests));
    return id;
  };
  const uint8_t id = import("Kids", d);
  ASSERT_SAME(Status::kOk, b.store->pause(id, family::ProfileStore::kUntilResumed));
  ASSERT_SAME(FamilyStep::kPaused, b.ask(import("Children", d)));
  // Without the name or a device in common it is another profile.
  ASSERT_SAME(FamilyStep::kNone, b.ask(import("Others", other)));
}

void test_a_pause_goes_only_to_the_profile_that_was_renamed() {
  const clients::DeviceKey tablet = key("02:00:00:00:00:0a"), phone = key("02:00:00:00:00:0b");
  uint8_t kids, work;
  const auto two = [&](const char* a, const clients::DeviceKey& inA, const char* b,
                       const clients::DeviceKey& inB) {
    family::ProfileTablePtr t = family::makeProfileTable(HeapMemory::get());
    t->put(profile(a), kids);
    t->put(profile(b), work);
    ASSERT_SAME(Status::kOk, t->assign(kids, inA));
    ASSERT_SAME(Status::kOk, t->assign(work, inB));
    return t;
  };
  {
    Board b;
    ASSERT_SAME(Status::kOk, b.store->replaceAll(*two("Kids", tablet, "Work", phone)));
    ASSERT_SAME(Status::kOk, b.store->pause(kids, 30));
    ASSERT_SAME(Status::kOk, b.store->replaceAll(*two("Children", tablet, "Office", phone)));
    ASSERT_SAME(FamilyStep::kPaused, b.ask(kids));
    ASSERT_SAME(FamilyStep::kNone, b.ask(work));
  }
  // Kids is still there: its tablet only moved to a new profile.
  Board b;
  ASSERT_SAME(Status::kOk, b.store->replaceAll(*two("Kids", tablet, "Work", phone)));
  ASSERT_SAME(Status::kOk, b.store->pause(kids, 30));
  ASSERT_SAME(Status::kOk, b.store->replaceAll(*two("Kids", phone, "Tablets", tablet)));
  ASSERT_SAME(FamilyStep::kPaused, b.ask(kids));
  ASSERT_SAME(FamilyStep::kNone, b.ask(work));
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

void test_a_pause_that_ends_in_a_bedtime() {
  Board b;  // 20:00
  const uint8_t id = b.add(kids());
  ASSERT_SAME(Status::kOk, b.store->pause(id, 120));
  family::Closed c = b.store->closed(0);
  ASSERT_SAME(family::Closure::By::kPause, c.by);
  TEST_ASSERT_EQUAL_STRING("22:00", c.untilText);
  TEST_ASSERT_TRUE(c.thenBedtime);
  TEST_ASSERT_EQUAL_STRING("07:00", c.backText);
  TEST_ASSERT_EQUAL_INT64(c.until + 9 * 3600, c.backAt);
  ASSERT_SAME(Status::kOk, b.store->pause(id, 59));  // it is open for a minute
  TEST_ASSERT_FALSE(b.store->closed(0).thenBedtime);
  ASSERT_SAME(Status::kOk, b.store->pause(id, 60));
  TEST_ASSERT_TRUE(b.store->closed(0).thenBedtime);
  // A bedtime without an end lasts longer than a pause with one.
  Profile p = profile("Kids");
  p.id = id;
  p.addBedtime({0x7F, 540, 540});
  b.add(p);
  c = b.store->closed(0);
  ASSERT_SAME(family::Closure::By::kBedtime, c.by);
  TEST_ASSERT_EQUAL_STRING("", c.untilText);
  ASSERT_SAME(family::Closure::By::kPause, c.other.by);
}

void test_the_day_is_named_from_24_hours_on() {
  Board b;  // Friday 20:00
  const uint8_t id = b.add(profile("Kids"));
  b.store->pause(id, 24 * 60 - 1);
  TEST_ASSERT_EQUAL_STRING("19:59", b.store->closed(0).untilText);
  b.store->pause(id, 24 * 60);
  TEST_ASSERT_EQUAL_STRING("Sat 20:00", b.store->closed(0).untilText);
}

// A pause made while the clock was years ahead must not last for years.
void test_a_pause_from_a_wrong_clock() {
  Board b;
  const uint8_t id = b.add(profile("Kids"));
  b.clock.setLocal(2030, 1, 2, 20, 0);
  ASSERT_SAME(Status::kOk, b.store->pause(id, 30));
  ASSERT_SAME(FamilyStep::kPaused, b.ask(id));
  b.clock.setLocal(2026, 1, 2, 20, 0);
  b.store->tick();
  ASSERT_SAME(FamilyStep::kNone, b.ask(id));
  // The longest one holds, also when the clock is corrected by a moment.
  ASSERT_SAME(Status::kOk, b.store->pause(id, family::kMaxPauseMinutes));
  b.clock.setLocal(2026, 1, 2, 19, 59, 58);
  b.store->tick();
  ASSERT_SAME(FamilyStep::kPaused, b.ask(id));
}

// Not only skipped: it would come back when its end is less than a week away.
void test_a_pause_from_a_wrong_clock_does_not_come_back() {
  Board b;
  Arp arp;
  clients::DeviceStore seen(b.fs, {}, HeapMemory::get(), b.lock, arp, b.log, b.clock);
  const uint8_t id = b.add(profile("Kids")), other = b.add(profile("Guests"));
  b.clock.setLocal(2026, 1, 12, 20, 0);
  ASSERT_SAME(Status::kOk, b.store->pause(id, 30));
  ASSERT_SAME(Status::kOk, b.store->pause(other, ProfileStore::kUntilResumed));
  const std::string paused = b.file();
  b.clock.setLocal(2026, 1, 2, 20, 0);
  b.clock.setSynced(false);
  b.store->learn(seen);  // nobody can know yet
  TEST_ASSERT_TRUE(paused == b.file());
  b.clock.setSynced(true);
  b.fs.failOpenWrite = true;
  b.store->learn(seen);
  TEST_ASSERT_TRUE(paused == b.file());
  b.fs.failOpenWrite = false;
  b.clock.advanceSeconds(61);
  b.store->learn(seen);
  TEST_ASSERT_FALSE(paused == b.file());
  int writes = 0;
  b.fs.onWrite = [&] { writes++; };
  for (const bool restarted : {false, true}) {
    if (restarted) b.restart();
    b.clock.setLocal(2026, 1, 2, 20, 0);
    for (int h = 0; h < 12 * 24; h++) {
      b.pass(3600);
      b.store->learn(seen);
      ASSERT_SAME(FamilyStep::kNone, b.ask(id));
      ASSERT_SAME(FamilyStep::kPaused, b.ask(other));
    }
  }
  TEST_ASSERT_EQUAL(0, writes);
  // A file that can't be read stays as it is; the pause is gone all the same.
  const std::string damaged = paused + "z\n";
  b.clock.setLocal(2026, 1, 2, 20, 0);
  b.fs.put(kFile, MemFileSystem::Bytes(damaged.begin(), damaged.end()));
  b.restart();
  b.store->learn(seen);
  b.pass(9 * 86400);
  ASSERT_SAME(FamilyStep::kNone, b.ask(id));
  TEST_ASSERT_TRUE(damaged == b.file());
  TEST_ASSERT_TRUE(b.store->incomplete());
}

// tick() reckons for a table; an edit may put another one in its place before or meanwhile.
void test_a_tick_and_an_edit() {
  Board b;
  const uint8_t id = b.add(profile("Kids"));
  b.store->tick();
  Profile p = kids();
  p.id = id;
  b.clock.setLocal(2026, 1, 2, 20, 59, 59);
  b.store->tick();
  b.add(p);  // tick() would have looked again in an hour
  b.pass(1);
  ASSERT_SAME(FamilyStep::kPaused, b.ask(id));

  struct Busy final : hal::IClock {
    uint64_t monotonicMs() const override { return 1000; }
    bool wallClockSynced() const override { return true; }
    int64_t unixTime() const override { return now; }
    util::CivilTime localTimeAt(int64_t t) const override {
      if (meanwhile) {
        const auto f = meanwhile;
        meanwhile = nullptr;
        f();
      }
      return util::civilFromUnix(t, 0);
    }
    int64_t now = 1767391200;  // 22:00
    mutable std::function<void()> meanwhile;
  } clock;
  ProfileStore s(b.fs, {}, HeapMemory::get(), b.lock, b.log, clock);
  s.begin();
  const auto closed = [&] { return s.closed(0).by != family::Closure::By::kNothing; };
  TEST_ASSERT_TRUE(closed());
  clock.meanwhile = [&] {
    size_t n;
    uint8_t other;
    s.remove(id, n);
    s.put(profile("Guests"), other);  // in the place of "Kids"
  };
  s.tick(true);
  TEST_ASSERT_FALSE(closed());
}

void test_an_edit_that_cannot_be_saved_changes_nothing() {
  Board b;
  const uint8_t id = b.add(kids());
  b.store->assign(id, key("02:00:00:00:00:0a"));
  const std::string before = b.file();
  const uint32_t gen = b.store->generation();
  uint8_t other;
  size_t n = 9;
  b.fs.failOpenWrite = true;
  ASSERT_SAME(Status::kNotSaved, b.store->put(profile("Guests"), other));
  ASSERT_SAME(Status::kNotSaved, b.store->remove(id, n));
  TEST_ASSERT_EQUAL(0, n);
  ASSERT_SAME(Status::kNotSaved, b.store->pause(id, 5));
  ASSERT_SAME(Status::kNotSaved, b.store->assign(0, key("02:00:00:00:00:0a")));
  b.fs.failOpenWrite = false;
  HeapMemory::limit = HeapMemory::used + 1000;
  ASSERT_SAME(Status::kNoMemory, b.store->remove(id, n));
  HeapMemory::limit = HeapMemory::used + sizeof(family::ProfileTable) + 1000;
  ASSERT_SAME(Status::kNotSaved, b.store->remove(id, n));
  HeapMemory::reset();
  TEST_ASSERT_EQUAL(gen, b.store->generation());
  TEST_ASSERT_EQUAL(id, b.profileOf(kMac));
  ASSERT_SAME(FamilyStep::kNone, b.ask(id));
  TEST_ASSERT_TRUE(before == b.file());
  ASSERT_SAME(Status::kOk, b.store->remove(id, n));
  TEST_ASSERT_EQUAL(1, n);
  TEST_ASSERT_NOT_EQUAL(gen, b.store->generation());
}

// Another page has removed "Kids" and made "Guests", which got its id.
void test_an_old_page_does_not_change_another_profile() {
  Board b;
  size_t n;
  const uint8_t kidsId = b.add(kids());
  ASSERT_SAME(Status::kOk, b.store->remove(kidsId, n, "Kids"));
  ASSERT_SAME(Status::kNotFound, b.store->pause(kidsId, 5, "Kids"));
  const uint8_t id = b.add(profile("Guests"));
  TEST_ASSERT_EQUAL(kidsId, id);
  const std::string before = b.file();
  Profile p = profile("Children");
  p.id = id;
  uint8_t out;
  ASSERT_SAME(Status::kNotTheSame, b.store->remove(id, n, "Kids"));
  ASSERT_SAME(Status::kNotTheSame, b.store->pause(id, 5, "Kids"));
  ASSERT_SAME(Status::kNotTheSame, b.store->put(p, out, nullptr, 0, "Kids"));
  ASSERT_SAME(Status::kNotTheSame, b.store->assign(id, key("10.0.0.1"), "Kids"));
  TEST_ASSERT_TRUE(before == b.file());
  ASSERT_SAME(Status::kOk, b.store->assign(0, key("10.0.0.1"), "Everyone"));
  ASSERT_SAME(Status::kOk, b.store->put(p, out, nullptr, 0, "Guests"));
  ASSERT_SAME(Status::kOk, b.store->pause(id, 5, "Children"));
  ASSERT_SAME(Status::kOk, b.store->remove(id, n));
}

// Nothing mounted: no limits are in effect, and nobody may take that for "there are none".
void test_without_a_file_system_the_profiles_count_as_not_loaded() {
  Board b;
  b.add(kids());
  const std::string before = b.file();
  b.fs.unmounted = true;
  ProfileStore s(b.fs, {}, HeapMemory::get(), b.lock, b.log, b.clock);
  TEST_ASSERT_TRUE(s.begin());
  TEST_ASSERT_TRUE(s.incomplete());
  Status why;
  s.copy(&why);
  ASSERT_SAME(Status::kNotLoaded, why);
  uint8_t id;
  ASSERT_SAME(Status::kNotLoaded, s.put(profile("New"), id));
  ASSERT_SAME(ProfileStore::StartAgain::kNotSaved, s.startAgain());
  ASSERT_SAME(Status::kNotSaved, s.replaceAll(*family::makeProfileTable(HeapMemory::get())));
  TEST_ASSERT_TRUE(s.incomplete());
  b.fs.unmounted = false;
  TEST_ASSERT_TRUE(before == b.file());
  TEST_ASSERT_TRUE(s.begin() && !s.incomplete());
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

// Read to its end, but not what was written. Never "no limits" without a word, and never replaced
// by an edit.
void test_a_file_with_other_content() {
  Board b;
  const uint8_t id = b.add(kids());
  b.add(profile("Guests"));
  ASSERT_SAME(Status::kOk, b.store->assign(id, key("02:00:00:00:00:0a")));
  const std::string whole = b.file();
  const auto changed = [&](const char* from, const char* to) {
    std::string t = whole;
    return t.replace(t.find(from), strlen(from), to);
  };
  std::string large = whole;
  while (large.size() <= family::ProfileTable::kMaxTextBytes) large += "s 1 tiktok\n";
  const struct {
    std::string text;
    size_t profiles;  // that apply all the same
  } cases[] = {{changed("p 1 ", "q 1 "), 1},
               {changed("p 2 ", "p 1 "), 1},
               {changed("Guests\n", "Guests\ns 2 hologram\n"), 2},  // a service of newer firmware
               {changed("Guests\n", "Guests\n\n"), 2},
               {changed("b 1 127 1260 420", "b 1 127 1260 4200"), 2},
               {changed("d 1 ", "d 7 "), 2},
               {changed("profiles 1", "profiles 2"), 2},
               {whole.substr(whole.find('\n') + 1), 2},
               {std::string(whole.size(), '\xff'), 0},
               {whole.substr(0, whole.size() - 1), 2},  // cut
               {"", 0},
               {large, 2}};
  for (const auto& c : cases) {
    b.fs.put(kFile, MemFileSystem::Bytes(c.text.begin(), c.text.end()));
    TEST_ASSERT_TRUE(b.restart());
    TEST_ASSERT_TRUE_MESSAGE(b.store->incomplete(), c.text.substr(0, 80).c_str());
    TEST_ASSERT_EQUAL(c.profiles, b.store->size());
    uint8_t other;
    ASSERT_SAME(Status::kNotLoaded, b.store->put(profile("New"), other));
    ASSERT_SAME(Status::kNotLoaded, b.store->pause(id, 5));
    TEST_ASSERT_TRUE(c.text == b.file());
    ASSERT_SAME(StartAgain::kDone, b.store->startAgain());
    TEST_ASSERT_FALSE(b.store->incomplete());
    b.restart();
    TEST_ASSERT_FALSE(b.store->incomplete());
    TEST_ASSERT_EQUAL(c.profiles, b.store->size());
    b.add(profile("New"));
  }
}

// The read at boot stopped early, and the file has a line that nobody can read: the way out must
// not write the poorer table over what can be read by now.
void test_starting_again_keeps_the_better_read() {
  for (const size_t atBoot : {0, 15, 45}) {
    Board b;
    b.add(kids());
    b.add(profile("Guests"));
    ASSERT_SAME(Status::kOk, b.store->assign(1, key("02:00:00:00:00:0a")));
    const std::string whole = b.file(), damaged = whole + "z of newer firmware\n";
    b.fs.put(kFile, MemFileSystem::Bytes(damaged.begin(), damaged.end()));
    b.fs.shortReadPath = kFile;
    b.fs.shortReadAt = atBoot;
    b.restart();
    TEST_ASSERT_LESS_THAN(2, b.store->size());
    b.fs.shortReadPath = "";
    ASSERT_SAME(StartAgain::kDone, b.store->startAgain());
    TEST_ASSERT_EQUAL(2, b.store->size());
    TEST_ASSERT_EQUAL(1, b.profileOf(kMac));
    TEST_ASSERT_EQUAL_STRING(whole.c_str(), b.file().c_str());
  }
}

void test_a_worse_read_takes_no_limits_away() {
  Board b;
  const uint8_t id = b.add(kids());
  b.add(profile("Guests"));
  const std::string whole = b.file();
  b.clock.setLocal(2026, 1, 2, 23, 0);
  b.fs.shortReadPath = kFile;
  b.fs.shortReadAt = whole.find("Guests") + 3;
  b.restart();
  for (const size_t later : {size_t{0}, size_t{13}, b.fs.shortReadAt}) {
    b.fs.shortReadAt = later;
    uint8_t other;
    ASSERT_SAME(Status::kNotLoaded, b.store->put(profile("New"), other));
    ASSERT_SAME(FamilyStep::kPaused, b.ask(id));
  }
  ASSERT_SAME(StartAgain::kDone, b.store->startAgain());
  ASSERT_SAME(FamilyStep::kPaused, b.ask(id));
  TEST_ASSERT_EQUAL_STRING(whole.substr(0, whole.find("p 2")).c_str(), b.file().c_str());
}

void test_an_import_replaces_a_file_that_cannot_be_read() {
  Board b;
  const uint8_t id = b.add(kids());
  b.store->pause(id, ProfileStore::kUntilResumed);
  const std::string whole = b.file();
  const family::ProfileTablePtr t = family::makeProfileTable(HeapMemory::get());
  uint8_t other;
  t->put(profile("Kids"), other);
  // Its pauses count if it can be read by now.
  b.fs.failReadPath = kFile;
  b.restart();
  TEST_ASSERT_TRUE(b.store->incomplete());
  ASSERT_SAME(FamilyStep::kNone, b.ask(id));
  b.fs.failReadPath = "";
  ASSERT_SAME(Status::kOk, b.store->replaceAll(*t));
  ASSERT_SAME(FamilyStep::kPaused, b.ask(other));
  TEST_ASSERT_FALSE(b.store->incomplete());
  // Damaged for good.
  b.fs.put(kFile, MemFileSystem::Bytes(whole.begin() + 3, whole.end()));
  b.restart();
  TEST_ASSERT_TRUE(b.store->incomplete());
  ASSERT_SAME(Status::kOk, b.store->replaceAll(*t));
  TEST_ASSERT_FALSE(b.store->incomplete());
  ASSERT_SAME(StartAgain::kNotNeeded, b.store->startAgain());
  b.add(profile("New"));
}

void test_no_memory_at_boot_limits_nobody_and_keeps_the_file() {
  Board b;
  const uint8_t id = b.add(kids());
  const std::string whole = b.file();
  b.store.reset();
  HeapMemory::limit = HeapMemory::used + 1000;
  TEST_ASSERT_FALSE(b.restart());
  TEST_ASSERT_TRUE(b.store->incomplete());  // never "there are no limits"
  ASSERT_SAME(FamilyStep::kNone, b.ask(id));
  TEST_ASSERT_EQUAL(0, b.profileOf(kMac));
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

void test_the_blockers_own_name_opens_in_a_bedtime() {
  Board b;
  const uint8_t id = b.add(kids());
  b.clock.setLocal(2026, 1, 2, 23, 0);
  b.store->tick();
  const auto ask = [&](const char* name) {
    dns::Query q;
    dns::RewriteAnswer rw;
    dns::makeSelfQuery(name, dns::kTypeA, q);
    family::Explained e;
    const FamilyStep step = b.store->decide(id, q, rw);
    ASSERT_SAME(step, b.store->explain(id, q, rw, e));
    return step;
  };
  ASSERT_SAME(FamilyStep::kNone, ask("s3adblock"));
  for (const char* other : {"s3adbloc", "s3adblock2", "s3adblock.example.com", "nas.home"})
    ASSERT_SAME(FamilyStep::kPaused, ask(other));
}

}  // namespace

void runStoreTests() {
  RUN_TEST(test_bedtimes_start_and_end_by_themselves);
  RUN_TEST(test_without_the_time_the_internet_stays_on);
  RUN_TEST(test_pauses);
  RUN_TEST(test_a_pause_survives_a_new_name);
  RUN_TEST(test_a_pause_goes_only_to_the_profile_that_was_renamed);
  RUN_TEST(test_a_pause_and_a_bedtime_at_once);
  RUN_TEST(test_a_pause_that_ends_in_a_bedtime);
  RUN_TEST(test_the_day_is_named_from_24_hours_on);
  RUN_TEST(test_a_pause_from_a_wrong_clock);
  RUN_TEST(test_a_pause_from_a_wrong_clock_does_not_come_back);
  RUN_TEST(test_a_tick_and_an_edit);
  RUN_TEST(test_an_edit_that_cannot_be_saved_changes_nothing);
  RUN_TEST(test_an_old_page_does_not_change_another_profile);
  RUN_TEST(test_without_a_file_system_the_profiles_count_as_not_loaded);
  RUN_TEST(test_a_damaged_file);
  RUN_TEST(test_a_file_with_other_content);
  RUN_TEST(test_starting_again_keeps_the_better_read);
  RUN_TEST(test_a_worse_read_takes_no_limits_away);
  RUN_TEST(test_an_import_replaces_a_file_that_cannot_be_read);
  RUN_TEST(test_no_memory_at_boot_limits_nobody_and_keeps_the_file);
  RUN_TEST(test_the_blockers_own_name_opens_in_a_bedtime);
}
