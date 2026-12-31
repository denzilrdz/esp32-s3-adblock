// Tests for lib/core/rules/rewrite_store: DNS rewrites with their file, also without a clock,
// with a damaged file, failed writes and without memory.

#include <unity.h>

#include <cstring>
#include <string>

#include "fakes/capturing_logger.h"
#include "fakes/fake_clock.h"
#include "fakes/heap_memory.h"
#include "fakes/mem_file_system.h"
#include "rules/rewrite_store.h"

using rules::RewriteStatus;
using rules::RewriteStore;
using Save = RewriteStore::SaveResult;
using StartAgain = RewriteStore::StartAgain;

static constexpr const char* kFile = "/rewrites.txt";
static constexpr int64_t kUnix = 1800000000;

struct CheckedLock final : hal::ILock {
  void lock() override {
    TEST_ASSERT_FALSE(held);
    held = true;
  }
  void unlock() override { held = false; }
  bool held = false;
};

struct Rig {
  MemFileSystem fs;
  CheckedLock lock;
  CapturingLogger log;
  FakeClock clock;
  RewriteStore store{fs, {}, HeapMemory::get(), lock, log, clock};

  explicit Rig(const std::string& file = "", bool synced = true) {
    if (!file.empty()) put(kFile, file);
    clock.setUnix(kUnix);
    clock.setSynced(synced);
    fs.onWrite = [this] { TEST_ASSERT_FALSE_MESSAGE(lock.held, "flash written under the DNS lock"); };
  }
  void put(const char* path, const std::string& text) {
    fs.put(path, MemFileSystem::Bytes(text.begin(), text.end()));
  }
  void damage(size_t readable) {
    fs.shortReadPath = kFile;
    fs.shortReadAt = readable;
  }
  std::string file(const char* path = kFile) {
    const auto it = fs.files().find(path);
    return it == fs.files().end() ? "<no file>" : std::string(it->second.begin(), it->second.end());
  }
  // "nas.home tmp.home~": ~ for one with an end.
  std::string names() {
    rules::RewriteView v[rules::RewriteTable::kMax];
    std::string out;
    const size_t n = store.list(v, rules::RewriteTable::kMax);
    for (size_t i = 0; i < n; i++)
      out += (i ? " " : "") + std::string(v[i].domain) + (v[i].permanent() ? "" : "~");
    return out;
  }
  bool resolves(const char* name) {
    dns::Query q{};
    q.qnameLen = strlen(name);
    memcpy(q.qname, name, q.qnameLen);
    dns::RewriteAnswer a;
    return store.resolve(q, a);
  }
  RewriteStatus add(const char* d, const char* t, uint32_t minutes, bool failed = false) {
    bool writeFailed;
    const RewriteStatus st = store.add(d, t, minutes, writeFailed);
    TEST_ASSERT_EQUAL(failed, writeFailed);
    return st;
  }
};

static rules::RewriteTablePtr one(const char* domain, const char* target) {
  auto t = rules::makeRewriteTable(HeapMemory::get());
  t->addFromFile(domain, target);
  return t;
}

void setUp() {
  HeapMemory::reset();
}
void tearDown() {
  HeapMemory::reset();
  TEST_ASSERT_EQUAL(0, HeapMemory::used);
}

static void test_changes_are_saved_and_come_back() {
  Rig r;
  TEST_ASSERT_TRUE(r.store.begin());
  TEST_ASSERT_FALSE(r.resolves("nas.home"));
  TEST_ASSERT_TRUE(r.add("nas.home", "10.0.0.1", 0) == RewriteStatus::kAdded);
  TEST_ASSERT_TRUE(r.add("tmp.home", "10.0.0.2", 60) == RewriteStatus::kAdded);
  TEST_ASSERT_EQUAL_STRING("nas.home 10.0.0.1 0\ntmp.home 10.0.0.2 1800003600\n", r.file().c_str());
  Rig back(r.file());
  back.store.begin();
  back.store.tickTimes();
  TEST_ASSERT_EQUAL_STRING("nas.home tmp.home~", back.names().c_str());
  TEST_ASSERT_TRUE(back.resolves("tmp.home"));
  back.clock.advanceSeconds(3601);
  back.store.tickTimes();
  TEST_ASSERT_FALSE(back.resolves("tmp.home"));
  bool failed;
  TEST_ASSERT_TRUE(back.store.remove("nas.home", "10.0.0.1", failed) == RewriteStatus::kRemoved);
  TEST_ASSERT_EQUAL_STRING("", back.file().c_str());
}

static void test_without_a_clock_the_permanent_ones_are_saved() {
  Rig r("", false);
  r.store.begin();
  r.add("nas.home", "10.0.0.1", 0);
  r.add("tmp.home", "10.0.0.2", 60);
  TEST_ASSERT_EQUAL_STRING("nas.home 10.0.0.1 0\n", r.file().c_str());
  TEST_ASSERT_TRUE(r.store.saveChanges() == Save::kWaiting);
  r.clock.setSynced(true);
  r.store.tickTimes();
  TEST_ASSERT_TRUE(r.store.saveChanges() == Save::kSaved);
  TEST_ASSERT_EQUAL_STRING("nas.home 10.0.0.1 0\ntmp.home 10.0.0.2 1800003600\n", r.file().c_str());
}

static void test_a_failed_write_is_retried_every_minute() {
  Rig r;
  r.store.begin();
  r.fs.failOpenWrite = true;
  TEST_ASSERT_TRUE(r.add("nas.home", "10.0.0.1", 0, true) == RewriteStatus::kAdded);
  TEST_ASSERT_TRUE(r.resolves("nas.home"));  // works meanwhile
  r.fs.failOpenWrite = false;
  TEST_ASSERT_TRUE(r.store.saveChanges() == Save::kFailed);
  r.clock.advanceSeconds(61);
  TEST_ASSERT_TRUE(r.store.saveChanges() == Save::kSaved);
  TEST_ASSERT_EQUAL_STRING("nas.home 10.0.0.1 0\n", r.file().c_str());
}

static const std::string kTwo = "nas.home 10.0.0.1 0\nlong.home 10.0.0.2 0\n";

// Safe search has put its answer there before the rewrites are asked.
static void test_a_name_without_a_rewrite_leaves_the_answer_as_it_is() {
  Rig r(kTwo);
  r.store.begin();
  dns::RewriteAnswer a;
  a.hops = 1;
  a.ttl = 7;
  a.hasV6 = true;
  dns::Query q{};
  q.qnameLen = strlen("www.google.com");
  memcpy(q.qname, "www.google.com", q.qnameLen);
  TEST_ASSERT_FALSE(r.store.resolve(q, a));
  TEST_ASSERT_TRUE(a.hops == 1 && a.ttl == 7 && a.hasV6);
  q.qnameLen = strlen("nas.home");
  memcpy(q.qname, "nas.home", q.qnameLen);
  TEST_ASSERT_TRUE(r.store.resolve(q, a));
  TEST_ASSERT_TRUE(a.hops == 0 && a.ttl != 7 && a.hasV4 && !a.hasV6);
}

static void test_a_damaged_file_is_left_alone_until_the_owner_decides() {
  Rig r(kTwo);
  r.damage(30);
  r.store.begin();
  TEST_ASSERT_TRUE(r.store.incomplete());
  TEST_ASSERT_EQUAL_STRING("nas.home", r.names().c_str());
  TEST_ASSERT_TRUE(r.add("new.home", "10.0.0.3", 0) == RewriteStatus::kNotLoaded);
  bool noMemory;
  TEST_ASSERT_NULL(r.store.permanent(noMemory).get());
  TEST_ASSERT_FALSE(noMemory);
  TEST_ASSERT_TRUE(r.store.saveChanges() == Save::kWaiting);
  TEST_ASSERT_EQUAL_STRING(kTwo.c_str(), r.file().c_str());

  // A write that fails changes nothing.
  r.fs.failOpenWrite = true;
  TEST_ASSERT_TRUE(r.store.startAgain() == StartAgain::kNotSaved);
  TEST_ASSERT_TRUE(r.store.incomplete());
  TEST_ASSERT_EQUAL_STRING(kTwo.c_str(), r.file().c_str());
  r.fs.failOpenWrite = false;

  r.fs.onChange = [&] {  // the damage is in the old file only
    if (r.fs.files().count(kFile) == 0) r.fs.shortReadPath.clear();
  };
  TEST_ASSERT_TRUE(r.store.startAgain() == StartAgain::kDone);
  TEST_ASSERT_FALSE(r.store.incomplete());
  TEST_ASSERT_EQUAL_STRING("nas.home 10.0.0.1 0\n", r.file().c_str());
  TEST_ASSERT_TRUE(r.add("new.home", "10.0.0.3", 0) == RewriteStatus::kAdded);
  TEST_ASSERT_NOT_NULL(r.store.permanent(noMemory).get());
  TEST_ASSERT_TRUE(r.store.startAgain() == StartAgain::kNotNeeded);
}

static void test_a_line_that_makes_no_sense_is_a_damaged_file() {
  const std::string file = "nas.home 10.0.0.1 0\ntmp.home 10.0.0.2 1800003600\nlo=g.home 10.0.0.3 0\n";
  Rig r(file);
  r.store.begin();
  r.store.tickTimes();
  TEST_ASSERT_TRUE(r.store.incomplete());
  TEST_ASSERT_EQUAL_STRING("nas.home tmp.home~", r.names().c_str());
  TEST_ASSERT_TRUE(r.add("new.home", "10.0.0.4", 0) == RewriteStatus::kNotLoaded);
  TEST_ASSERT_TRUE(r.resolves("tmp.home"));  // read again, and still there
  r.clock.advanceSeconds(60);
  TEST_ASSERT_TRUE(r.store.saveChanges() == Save::kWaiting);
  bool noMemory = true;
  TEST_ASSERT_NULL(r.store.permanent(noMemory).get());
  TEST_ASSERT_FALSE(noMemory);
  TEST_ASSERT_EQUAL_STRING(file.c_str(), r.file().c_str());
  TEST_ASSERT_TRUE(r.store.startAgain() == StartAgain::kDone);
  TEST_ASSERT_FALSE(r.store.incomplete());
  TEST_ASSERT_EQUAL_STRING("nas.home 10.0.0.1 0\ntmp.home 10.0.0.2 1800003600\n", r.file().c_str());
  TEST_ASSERT_TRUE(r.add("new.home", "10.0.0.4", 0) == RewriteStatus::kAdded);
  // An end that has passed is no damage.
  Rig over("nas.home 10.0.0.1 0\ntmp.home 10.0.0.2 1000\n");
  over.store.begin();
  over.store.tickTimes();
  TEST_ASSERT_FALSE(over.store.incomplete());
  TEST_ASSERT_EQUAL_STRING("nas.home", over.names().c_str());
}

// v0.10.0 accepted names that the device answers itself by now: no damage, they just do nothing.
static void test_a_rewrite_for_a_name_that_became_local_is_no_damage() {
  Rig r("_dns.resolver.arpa 192.168.1.2 1800003600\nnas.home 10.0.0.1 1800003600\n");
  r.store.begin();
  r.store.tickTimes();
  TEST_ASSERT_FALSE(r.store.incomplete());
  TEST_ASSERT_EQUAL_STRING("nas.home~", r.names().c_str());
  TEST_ASSERT_TRUE(r.add("new.home", "10.0.0.4", 0) == RewriteStatus::kAdded);
}

static void test_starting_again_keeps_the_better_read_and_the_timed_ones() {
  Rig r("nas.home 10.0.0.1 0\ntmp.home 10.0.0.2 1800003600\nlost.home 10.0.0.3 0\n");
  r.damage(5);
  r.store.begin();
  TEST_ASSERT_EQUAL_STRING("", r.names().c_str());
  r.fs.shortReadAt = 60;
  r.fs.onChange = [&] {
    if (r.fs.files().count(kFile) == 0) r.fs.shortReadPath.clear();
  };
  TEST_ASSERT_TRUE(r.store.startAgain() == StartAgain::kDone);
  TEST_ASSERT_EQUAL_STRING("nas.home tmp.home~", r.names().c_str());
  TEST_ASSERT_TRUE(r.resolves("tmp.home"));
  TEST_ASSERT_EQUAL_STRING("nas.home 10.0.0.1 0\ntmp.home 10.0.0.2 1800003600\n", r.file().c_str());
}

static void test_a_worse_read_takes_nothing_away() {
  Rig r(kTwo);
  r.damage(30);
  r.store.begin();
  r.fs.shortReadAt = 3;
  TEST_ASSERT_TRUE(r.add("new.home", "10.0.0.3", 0) == RewriteStatus::kNotLoaded);
  TEST_ASSERT_EQUAL_STRING("nas.home", r.names().c_str());
}

static void test_a_file_that_can_be_read_again_is_not_given_up() {
  Rig r(kTwo);
  r.fs.failReadPath = kFile;
  r.store.begin();
  TEST_ASSERT_TRUE(r.store.incomplete());
  r.fs.failReadPath.clear();
  TEST_ASSERT_TRUE(r.store.startAgain() == StartAgain::kReadable);
  TEST_ASSERT_FALSE(r.store.incomplete());
  TEST_ASSERT_EQUAL_STRING("nas.home long.home", r.names().c_str());
  TEST_ASSERT_EQUAL_STRING(kTwo.c_str(), r.file().c_str());
}

// Nothing mounted: an export must not take the lists for empty, and an import can't replace them.
static void test_without_a_file_system_the_rewrites_count_as_not_loaded() {
  Rig r(kTwo);
  r.fs.unmounted = true;
  TEST_ASSERT_TRUE(r.store.begin());
  TEST_ASSERT_TRUE(r.store.incomplete());
  bool noMemory = true;
  size_t dropped = 0;
  TEST_ASSERT_NULL(r.store.permanent(noMemory).get());
  TEST_ASSERT_FALSE(noMemory);
  TEST_ASSERT_FALSE(r.store.replacePermanent(*rules::makeRewriteTable(HeapMemory::get()), dropped, noMemory));
  r.fs.unmounted = false;
  TEST_ASSERT_EQUAL_STRING(kTwo.c_str(), r.file().c_str());
}

static void test_no_memory_is_not_a_damaged_file() {
  Rig r(kTwo);
  HeapMemory::limit = sizeof(rules::RewriteTable) + 100;
  TEST_ASSERT_TRUE(r.store.begin());
  TEST_ASSERT_TRUE(r.store.incomplete());
  TEST_ASSERT_TRUE(r.store.startAgain() == StartAgain::kNoMemory);
  bool noMemory;
  TEST_ASSERT_NULL(r.store.permanent(noMemory).get());
  TEST_ASSERT_TRUE(noMemory);
  TEST_ASSERT_EQUAL_STRING(kTwo.c_str(), r.file().c_str());
  HeapMemory::limit = SIZE_MAX;
  TEST_ASSERT_TRUE(r.store.startAgain() == StartAgain::kReadable);
  TEST_ASSERT_EQUAL_STRING("nas.home long.home", r.names().c_str());
}

static void test_no_memory_at_all() {
  Rig r(kTwo);
  HeapMemory::limit = 100;
  TEST_ASSERT_FALSE(r.store.begin());
  TEST_ASSERT_TRUE(r.store.incomplete());
  HeapMemory::limit = SIZE_MAX;
  TEST_ASSERT_FALSE(r.resolves("nas.home"));
  TEST_ASSERT_EQUAL_STRING("", r.names().c_str());
  TEST_ASSERT_TRUE(r.add("a.home", "10.0.0.1", 0) == RewriteStatus::kFull);
  TEST_ASSERT_TRUE(r.store.startAgain() == StartAgain::kNoMemory);
  r.store.tickTimes();
  r.store.saveChanges();
  bool noMemory;
  size_t dropped;
  TEST_ASSERT_NULL(r.store.permanent(noMemory).get());
  TEST_ASSERT_TRUE(noMemory);
  TEST_ASSERT_FALSE(r.store.replacePermanent(*one("a.home", "10.0.0.1"), dropped, noMemory));
  TEST_ASSERT_TRUE(noMemory);
  TEST_ASSERT_EQUAL_STRING(kTwo.c_str(), r.file().c_str());
}

static void test_import_is_saved_first_also_over_a_damaged_file() {
  Rig r(kTwo);
  r.store.begin();
  r.add("tmp.home", "10.0.0.5", 60);
  const std::string before = r.file();
  size_t dropped;
  bool noMemory;
  r.fs.failOpenWrite = true;
  TEST_ASSERT_FALSE(r.store.replacePermanent(*one("a.home", "10.0.0.9"), dropped, noMemory));
  TEST_ASSERT_FALSE(noMemory);
  TEST_ASSERT_EQUAL_STRING("nas.home long.home tmp.home~", r.names().c_str());
  TEST_ASSERT_EQUAL_STRING(before.c_str(), r.file().c_str());
  r.fs.failOpenWrite = false;
  HeapMemory::limit = HeapMemory::used + 2 * sizeof(rules::RewriteTable) + 100;  // not the text
  const auto next = one("a.home", "10.0.0.9");
  TEST_ASSERT_FALSE(r.store.replacePermanent(*next, dropped, noMemory));
  TEST_ASSERT_EQUAL_STRING(before.c_str(), r.file().c_str());
  HeapMemory::limit = SIZE_MAX;
  TEST_ASSERT_TRUE(r.store.replacePermanent(*next, dropped, noMemory));
  TEST_ASSERT_EQUAL_STRING("a.home tmp.home~", r.names().c_str());
  TEST_ASSERT_TRUE(r.store.saveChanges() == Save::kSaved);

  Rig bad(kTwo);
  bad.damage(30);
  bad.store.begin();
  bad.fs.onChange = [&] {
    if (bad.fs.files().count(kFile) == 0) bad.fs.shortReadPath.clear();
  };
  TEST_ASSERT_TRUE(bad.store.replacePermanent(*next, dropped, noMemory));
  TEST_ASSERT_FALSE(bad.store.incomplete());
  TEST_ASSERT_EQUAL_STRING("a.home 10.0.0.9 0\n", bad.file().c_str());
}

static void test_import_without_a_clock_saves_the_timed_ones_later() {
  Rig r("", false);
  r.store.begin();
  r.add("tmp.home", "10.0.0.5", 60);
  size_t dropped;
  bool noMemory;
  TEST_ASSERT_TRUE(r.store.replacePermanent(*one("a.home", "10.0.0.9"), dropped, noMemory));
  TEST_ASSERT_EQUAL_STRING("a.home 10.0.0.9 0\n", r.file().c_str());
  TEST_ASSERT_TRUE(r.store.saveChanges() == Save::kWaiting);
  r.clock.setSynced(true);
  TEST_ASSERT_TRUE(r.store.saveChanges() == Save::kSaved);
  TEST_ASSERT_EQUAL_STRING("a.home 10.0.0.9 0\ntmp.home 10.0.0.5 1800003600\n", r.file().c_str());
}

static void test_files_of_older_firmware() {
  Rig r;
  r.put("/rewrites.tmp", kTwo);  // cut off between its two steps
  r.store.begin();
  TEST_ASSERT_EQUAL_STRING("nas.home long.home", r.names().c_str());
  TEST_ASSERT_EQUAL_STRING(kTwo.c_str(), r.file().c_str());
  Rig both(kTwo);
  both.put("/rewrites.tmp", "half");
  both.store.begin();
  TEST_ASSERT_EQUAL_STRING("<no file>", both.file("/rewrites.tmp").c_str());
}

// Larger than anything a firmware writes: an edit would throw away what doesn't fit.
static void test_a_file_that_is_too_large_is_a_damaged_file() {
  const size_t cap = rules::RewriteTable::kMaxTextBytes;
  Rig fits(kTwo + std::string(cap - kTwo.size(), '\n'));
  fits.store.begin();
  TEST_ASSERT_FALSE(fits.store.incomplete());
  // The limit is in the middle of the last line, and what is left of it looks fine.
  const size_t kept = strlen("cut.home 10.0.0.3 18000036");
  const std::string file =
      kTwo + std::string(cap - kTwo.size() - kept, '\n') + "cut.home 10.0.0.3 1800003600\n";
  Rig r(file);
  r.store.begin();
  TEST_ASSERT_TRUE(r.store.incomplete());
  TEST_ASSERT_EQUAL_STRING("nas.home long.home", r.names().c_str());
  TEST_ASSERT_TRUE(r.add("new.home", "10.0.0.4", 0) == RewriteStatus::kNotLoaded);
  bool noMemory = true;
  TEST_ASSERT_NULL(r.store.permanent(noMemory).get());
  TEST_ASSERT_FALSE(noMemory);
  TEST_ASSERT_EQUAL_STRING(file.c_str(), r.file().c_str());
  TEST_ASSERT_TRUE(r.store.startAgain() == StartAgain::kDone);
  TEST_ASSERT_FALSE(r.store.incomplete());
  TEST_ASSERT_EQUAL_STRING(kTwo.c_str(), r.file().c_str());
  TEST_ASSERT_TRUE(r.add("new.home", "10.0.0.4", 0) == RewriteStatus::kAdded);
}

static void test_why_names_the_entry() {
  Rig r("*.lan.home 10.0.0.1 0\n");
  r.store.begin();
  dns::Query q{};
  strcpy(q.qname, "a.lan.home");
  q.qnameLen = strlen(q.qname);
  dns::RewriteAnswer a;
  char rule[300];
  TEST_ASSERT_TRUE(r.store.explain(q, a, rule, sizeof(rule)));
  TEST_ASSERT_EQUAL_STRING("*.lan.home", rule);
}

// What a follower may not change: a name that has a permanent entry.
static void test_a_permanent_entry_at_a_name() {
  Rig r;
  r.store.begin();
  TEST_ASSERT_EQUAL(RewriteStatus::kAdded, r.add("nas.home", "192.168.1.10", 0));
  TEST_ASSERT_EQUAL(RewriteStatus::kAdded, r.add("tmp.home", "192.168.1.11", 10));
  TEST_ASSERT_TRUE(r.store.permanentAt("nas.home", "192.168.1.10"));
  TEST_ASSERT_TRUE(r.store.permanentAt("NAS.home.", "192.168.1.99"));  // it would be replaced
  TEST_ASSERT_FALSE(r.store.permanentAt("nas.home", "fd00::1"));       // another kind
  TEST_ASSERT_FALSE(r.store.permanentAt("tmp.home", "192.168.1.11"));
  TEST_ASSERT_FALSE(r.store.permanentAt("*.nas.home", "192.168.1.10"));
  TEST_ASSERT_FALSE(r.store.permanentAt("", ""));
}

int main() {
  UNITY_BEGIN();
  RUN_TEST(test_changes_are_saved_and_come_back);
  RUN_TEST(test_without_a_clock_the_permanent_ones_are_saved);
  RUN_TEST(test_a_failed_write_is_retried_every_minute);
  RUN_TEST(test_a_name_without_a_rewrite_leaves_the_answer_as_it_is);
  RUN_TEST(test_a_damaged_file_is_left_alone_until_the_owner_decides);
  RUN_TEST(test_a_line_that_makes_no_sense_is_a_damaged_file);
  RUN_TEST(test_a_rewrite_for_a_name_that_became_local_is_no_damage);
  RUN_TEST(test_starting_again_keeps_the_better_read_and_the_timed_ones);
  RUN_TEST(test_a_worse_read_takes_nothing_away);
  RUN_TEST(test_a_file_that_can_be_read_again_is_not_given_up);
  RUN_TEST(test_without_a_file_system_the_rewrites_count_as_not_loaded);
  RUN_TEST(test_no_memory_is_not_a_damaged_file);
  RUN_TEST(test_no_memory_at_all);
  RUN_TEST(test_import_is_saved_first_also_over_a_damaged_file);
  RUN_TEST(test_import_without_a_clock_saves_the_timed_ones_later);
  RUN_TEST(test_files_of_older_firmware);
  RUN_TEST(test_a_file_that_is_too_large_is_a_damaged_file);
  RUN_TEST(test_why_names_the_entry);
  RUN_TEST(test_a_permanent_entry_at_a_name);
  return UNITY_END();
}
