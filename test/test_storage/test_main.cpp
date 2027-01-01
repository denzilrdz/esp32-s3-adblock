// Tests for lib/core/diag/storage: which start may format the file system. A failed mount used
// to erase the owner's rules, bans, rewrites and totals without a word.

#include <unity.h>

#include "diag/storage.h"
#include "fakes/mem_kv_store.h"

using diag::StorageState;

namespace {

uint32_t slept = 0;
void sleepMs(uint32_t ms) {
  slept += ms;
}

struct PowerCut {};

// What is on the flash survives a restart; the counters are for one test.
struct FakePartition final : hal::IStoragePartition {
  enum class Content { kBlank, kGood, kDamaged, kEmptyFs } content = Content::kGood;
  int failMounts = 0;  // this many mounts fail although the content is fine
  bool failFormat = false;
  bool cutInFormat = false;  // power goes when half of the file system is written
  int mounts = 0, formats = 0;

  bool mount() override {
    mounts++;
    if (failMounts > 0) {
      failMounts--;
      return false;
    }
    return content == Content::kGood || content == Content::kEmptyFs;
  }
  bool blank() override { return content == Content::kBlank; }
  bool format() override {
    formats++;
    if (failFormat) return false;
    content = Content::kDamaged;
    if (cutInFormat) {
      cutInFormat = false;
      throw PowerCut();
    }
    content = Content::kEmptyFs;
    return true;
  }
};
using Content = FakePartition::Content;

struct Board {
  FakePartition flash;
  MemKvStore kv;
  // One start; a power cut in it is a false return.
  bool start(diag::StorageStart& s) {
    kv.restart();
    try {
      s = diag::openStorage(flash, kv, sleepMs);
      return true;
    } catch (const PowerCut&) {
      return false;
    }
  }
  diag::StorageStart start() {
    diag::StorageStart s;
    TEST_ASSERT_TRUE(start(s));
    return s;
  }
};

void expect(StorageState want, const diag::StorageStart& s) {
  TEST_ASSERT_EQUAL_STRING(diag::storageStateName(want), diag::storageStateName(s.state));
}

}  // namespace

void setUp() {
  slept = 0;
}
void tearDown() {}

static void test_good_storage_is_only_mounted() {
  Board b;
  const auto s = b.start();
  expect(StorageState::kOk, s);
  TEST_ASSERT_FALSE(s.formatted);
  TEST_ASSERT_EQUAL(1, b.flash.mounts);
  TEST_ASSERT_EQUAL(0, b.kv.writes);  // no flash wear at every start
  TEST_ASSERT_EQUAL(0, slept);
}

static void test_a_passing_fault_is_retried() {
  Board b;
  b.flash.failMounts = diag::kMountTries - 1;
  expect(StorageState::kOk, b.start());
  TEST_ASSERT_TRUE(b.flash.content == Content::kGood);
  TEST_ASSERT_EQUAL((diag::kMountTries - 1) * diag::kMountRetryMs, slept);
}

static void test_three_tries_within_a_second() {
  // In numbers: more would delay DNS at every start with damaged storage, one gives up on a hiccup.
  Board b;
  b.flash.content = Content::kDamaged;
  expect(StorageState::kUnreadable, b.start());
  TEST_ASSERT_EQUAL(3, b.flash.mounts);
  TEST_ASSERT_EQUAL(600, slept);
}

static void test_a_failed_mount_erases_nothing() {
  Board b;
  b.flash.failMounts = 5 * diag::kMountTries;
  for (int i = 0; i < 5; i++) {
    const auto s = b.start();
    expect(StorageState::kUnreadable, s);
    TEST_ASSERT_FALSE(s.formatted);
  }
  TEST_ASSERT_EQUAL(0, b.flash.formats);
  expect(StorageState::kOk, b.start());  // everything is still there
  TEST_ASSERT_TRUE(b.flash.content == Content::kGood);
}

static void test_the_first_start_formats() {
  Board b;
  b.flash.content = Content::kBlank;
  const auto s = b.start();
  expect(StorageState::kOk, s);
  TEST_ASSERT_TRUE(s.formatted && s.cleared);
  // The permission is used up: damage later on is not formatted.
  b.flash.content = Content::kDamaged;
  expect(StorageState::kUnreadable, b.start());
  TEST_ASSERT_EQUAL(1, b.flash.formats);
}

static void test_a_power_cut_in_the_first_format() {
  Board b;
  b.flash.content = Content::kBlank;
  b.flash.cutInFormat = true;
  diag::StorageStart s;
  TEST_ASSERT_FALSE(b.start(s));
  TEST_ASSERT_TRUE(b.flash.content == Content::kDamaged);  // not blank any more
  s = b.start();
  expect(StorageState::kOk, s);
  TEST_ASSERT_TRUE(s.formatted);
}

static void test_the_owner_starts_empty() {
  Board b;
  b.flash.content = Content::kDamaged;
  expect(StorageState::kUnreadable, b.start());
  TEST_ASSERT_TRUE(diag::allowStorageFormat(b.kv));
  b.flash.cutInFormat = true;
  diag::StorageStart s;
  TEST_ASSERT_FALSE(b.start(s));
  s = b.start();
  expect(StorageState::kOk, s);
  TEST_ASSERT_TRUE(s.formatted);
  s = b.start();
  expect(StorageState::kOk, s);
  TEST_ASSERT_FALSE(s.formatted);
  TEST_ASSERT_EQUAL(2, b.flash.formats);
}

static void test_storage_that_works_again_is_kept() {
  // Asked to start empty, but the restart alone cured it.
  Board b;
  TEST_ASSERT_TRUE(diag::allowStorageFormat(b.kv));
  const auto s = b.start();
  expect(StorageState::kOk, s);
  TEST_ASSERT_FALSE(s.formatted);
  TEST_ASSERT_TRUE(b.flash.content == Content::kGood);
  // And the old request doesn't wait for the next fault.
  b.flash.content = Content::kDamaged;
  expect(StorageState::kUnreadable, b.start());
  TEST_ASSERT_EQUAL(0, b.flash.formats);
}

static void test_a_format_that_fails_is_not_tried_at_every_start() {
  Board b;
  b.flash.content = Content::kDamaged;
  b.flash.failFormat = true;
  TEST_ASSERT_TRUE(diag::allowStorageFormat(b.kv));
  expect(StorageState::kBroken, b.start());
  expect(StorageState::kUnreadable, b.start());
  TEST_ASSERT_EQUAL(1, b.flash.formats);
}

static void test_nvs_faults() {
  // The owner's request can't be stored: they are told, and nothing is formatted.
  Board b;
  b.flash.content = Content::kDamaged;
  b.kv.failWrites = true;
  TEST_ASSERT_FALSE(diag::allowStorageFormat(b.kv));
  expect(StorageState::kUnreadable, b.start());
  // Unused flash holds nothing to lose: the board must work without NVS too.
  b.flash.content = Content::kBlank;
  expect(StorageState::kOk, b.start());
  // A permission that can't be taken back is reported, and taken back at a later start.
  Board c;
  TEST_ASSERT_TRUE(diag::allowStorageFormat(c.kv));
  c.kv.failWrites = true;
  TEST_ASSERT_FALSE(c.start().cleared);
  c.kv.failWrites = false;
  TEST_ASSERT_TRUE(c.start().cleared);
  c.flash.content = Content::kDamaged;
  expect(StorageState::kUnreadable, c.start());
}

int main(int, char**) {
  UNITY_BEGIN();
  RUN_TEST(test_good_storage_is_only_mounted);
  RUN_TEST(test_a_passing_fault_is_retried);
  RUN_TEST(test_three_tries_within_a_second);
  RUN_TEST(test_a_failed_mount_erases_nothing);
  RUN_TEST(test_the_first_start_formats);
  RUN_TEST(test_a_power_cut_in_the_first_format);
  RUN_TEST(test_the_owner_starts_empty);
  RUN_TEST(test_storage_that_works_again_is_kept);
  RUN_TEST(test_a_format_that_fails_is_not_tried_at_every_start);
  RUN_TEST(test_nvs_faults);
  return UNITY_END();
}
