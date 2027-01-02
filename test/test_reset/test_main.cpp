// Tests for lib/core/portal/reset: holding BOOT removes the Wi-Fi details, a static IP and
// the dashboard password, whatever write fails or the power is cut after.

#include <unity.h>

#include <cstring>
#include <string>

#include "auth/auth.h"
#include "auth/random_key.h"
#include "config/static_ip.h"
#include "fakes/fake_clock.h"
#include "fakes/fake_random.h"
#include "fakes/mem_kv_store.h"
#include "portal/reset.h"
#include "portal/saved_wifi.h"

using portal::ResetResult;

static const char* const kOld = "the forgotten password";
static const char* const kNew = "chosen after the reset";
// Both NVS namespaces in one store (no key is in both), so that a cut counts every write.
static MemKvStore kv;
static FakeRandom fakeRandom;

static auth::PasswordStore passwords(const char* fromFirmware = auth::kPlaceholderPassword) {
  return auth::PasswordStore(kv, fakeRandom, "admin", fromFirmware);
}

static bool wifiSaved() {
  return portal::loadWifi(kv, "YOUR_WIFI_SSID", "").any();
}

static std::string ipMode() {
  char mode[8] = "";
  kv.getString("ip_mode", mode, sizeof(mode));
  return mode;
}

static void configure() {
  kv = MemKvStore{};
  auth::PasswordStore s = passwords();
  TEST_ASSERT_TRUE(s.setInitial(kOld, nullptr));
  TEST_ASSERT_TRUE(s.lockInitial());
  portal::WifiStore wifi(kv);
  TEST_ASSERT_TRUE(wifi.saveWifi("Home", "wifi password"));
  portal::markJoined(kv);
  kv.setString("ip_mode", "static");
  kv.setString("bl_url", "https://example.com/list");  // any other setting
}

static void powerBack() {
  kv.failAfter = kv.failOnce = SIZE_MAX;
  kv.failWrites = false;
  kv.restart();
}

static void assertUntouched() {
  TEST_ASSERT_TRUE(passwords().verify("admin", kOld));
  TEST_ASSERT_FALSE(passwords().canSetInitial());
  TEST_ASSERT_TRUE(wifiSaved());
  TEST_ASSERT_EQUAL_STRING("static", ipMode().c_str());
  TEST_ASSERT_TRUE(portal::setupDone(kv));  // as at every start that joins
  TEST_ASSERT_FALSE(portal::needsPress(kv));
}

// Like the first start: setup network, new password, and nothing old gets in.
static void assertReset() {
  auth::PasswordStore s = passwords();
  TEST_ASSERT_FALSE(s.verify("admin", kOld));
  TEST_ASSERT_FALSE(s.verify("admin", ""));
  TEST_ASSERT_FALSE(s.verify("admin", auth::kPlaceholderPassword));
  TEST_ASSERT_TRUE(s.canSetInitial());
  TEST_ASSERT_FALSE(wifiSaved());
  TEST_ASSERT_TRUE(portal::needsPress(kv));
  TEST_ASSERT_EQUAL_STRING("dhcp", ipMode().c_str());
  char url[64];
  TEST_ASSERT_TRUE(kv.getString("bl_url", url, sizeof(url)));
}

static void setUpAgain() {
  auth::PasswordStore s = passwords();
  TEST_ASSERT_TRUE(s.setInitial(kNew, nullptr));
  portal::WifiStore wifi(kv, &kv);
  TEST_ASSERT_TRUE(wifi.saveWifi("Home", "wifi password"));
  TEST_ASSERT_TRUE(portal::needsPress(kv));  // a typing mistake: setup opens once more
  TEST_ASSERT_EQUAL(ResetResult::kNone, portal::finishReset(kv, kv));
  TEST_ASSERT_TRUE(s.lockInitial());
  TEST_ASSERT_TRUE(portal::setupDone(kv));
  TEST_ASSERT_FALSE(portal::needsPress(kv));
}

static void assertSetUpAgain() {
  TEST_ASSERT_EQUAL(ResetResult::kNone, portal::finishReset(kv, kv));
  TEST_ASSERT_TRUE(passwords().verify("admin", kNew));
  TEST_ASSERT_TRUE(wifiSaved());
}

void setUp() {
  fakeRandom = FakeRandom{};
  configure();
  kv.hideFailedErase = true;
}
void tearDown() {}

static void test_one_hold_resets_wifi_address_and_password() {
  TEST_ASSERT_EQUAL(ResetResult::kDone, portal::resetAccess(kv, kv));
  assertReset();
  TEST_ASSERT_EQUAL(ResetResult::kNone, portal::finishReset(kv, kv));  // nothing left to do
  setUpAgain();
  assertSetUpAgain();
}

static void test_a_normal_start_resets_nothing() {
  const size_t writes = kv.writes;
  TEST_ASSERT_EQUAL(ResetResult::kNone, portal::finishReset(kv, kv));
  TEST_ASSERT_EQUAL(writes, kv.writes);
  assertUntouched();
}

static void test_power_cut_after_every_write_is_finished_at_the_next_start() {
  const size_t before = kv.writes;
  portal::resetAccess(kv, kv);
  const size_t steps = kv.writes - before;
  TEST_ASSERT_GREATER_THAN(6, steps);
  for (size_t cut = 0; cut <= steps; cut++) {
    configure();
    kv.failAfter = kv.writes + cut;
    portal::resetAccess(kv, kv);
    // As it lies in flash: setup never opens while the old password is still there.
    kv.restart();
    if (!wifiSaved()) {
      TEST_ASSERT_FALSE(passwords().verify("admin", kOld));
      TEST_ASSERT_TRUE(portal::needsPress(kv));
    }
    // Joined without a password: nobody gets in without the code from the serial console.
    if (wifiSaved() && !passwords().verify("admin", kOld)) TEST_ASSERT_TRUE(passwords().mustChange());
    powerBack();
    const ResetResult r = portal::finishReset(kv, kv);
    if (cut == 0) {  // not even begun
      TEST_ASSERT_EQUAL(ResetResult::kNone, r);
      assertUntouched();
      continue;
    }
    TEST_ASSERT_EQUAL(cut == steps ? ResetResult::kNone : ResetResult::kDone, r);
    assertReset();
    setUpAgain();
    assertSetUpAgain();
  }
}

static void test_power_cut_while_finishing_is_finished_too() {
  for (size_t first = 1; first < 10; first++) {
    for (size_t second = 0; second < 10; second++) {
      configure();
      kv.failAfter = kv.writes + first;
      portal::resetAccess(kv, kv);
      kv.failAfter = kv.writes + second;
      kv.restart();
      portal::finishReset(kv, kv);
      powerBack();
      portal::finishReset(kv, kv);
      assertReset();
    }
  }
}

static void test_flash_that_takes_no_writes_changes_nothing() {
  kv.failWrites = true;
  TEST_ASSERT_EQUAL(ResetResult::kFailed, portal::resetAccess(kv, kv));
  powerBack();
  assertUntouched();
  TEST_ASSERT_EQUAL(ResetResult::kNone, portal::finishReset(kv, kv));
  assertUntouched();
}

static void test_password_that_cannot_be_erased_changes_nothing() {
  kv.failOnce = kv.writes + 2;  // the marks are written, the password stays
  TEST_ASSERT_EQUAL(ResetResult::kFailed, portal::resetAccess(kv, kv));
  powerBack();
  assertUntouched();
  // Reported as failed, so it must not happen by itself weeks later.
  TEST_ASSERT_EQUAL(ResetResult::kNone, portal::finishReset(kv, kv));
  assertUntouched();
  TEST_ASSERT_EQUAL(ResetResult::kDone, portal::resetAccess(kv, kv));  // hold again
  assertReset();
}

static void test_any_single_failed_write_never_leaves_setup_open_with_the_old_password() {
  for (size_t bad = 0; bad < 10; bad++) {
    configure();
    kv.failOnce = kv.writes + bad;
    const ResetResult r = portal::resetAccess(kv, kv);
    powerBack();
    if (r == ResetResult::kFailed) {
      assertUntouched();
      continue;
    }
    portal::finishReset(kv, kv);
    assertReset();
  }
}

static void test_wifi_that_cannot_be_erased_is_unfinished() {
  kv.failAfter = kv.writes + 3;  // the marks and the password
  TEST_ASSERT_EQUAL(ResetResult::kUnfinished, portal::resetAccess(kv, kv));
  kv.restart();
  TEST_ASSERT_TRUE(wifiSaved());
  TEST_ASSERT_TRUE(passwords().mustChange());
  TEST_ASSERT_EQUAL(ResetResult::kUnfinished, portal::finishReset(kv, kv));
  TEST_ASSERT_TRUE(portal::needsPress(kv));  // the name only looks erased: setup opens
  powerBack();
  TEST_ASSERT_EQUAL(ResetResult::kDone, portal::finishReset(kv, kv));
  assertReset();
}

// Nothing takes a write, but erased keys look gone until the next start.
static void test_a_failed_erase_never_looks_like_a_reset() {
  for (int holds = 0; holds < 3; holds++) {
    kv.failAfter = kv.writes + (holds == 0 ? 2 : 0);
    TEST_ASSERT_EQUAL(ResetResult::kFailed, portal::resetAccess(kv, kv));
  }
  kv.failWrites = false;
  kv.failAfter = SIZE_MAX;
  // Works again, in the same run: this one counts.
  TEST_ASSERT_EQUAL(ResetResult::kDone, portal::resetAccess(kv, kv));
  powerBack();
  TEST_ASSERT_FALSE(passwords().verify("admin", kOld));
}

struct ClosedStore final : hal::IKeyValueStore {  // a namespace that can't be opened
  bool getString(const char*, char*, size_t) const override { return false; }
  bool setString(const char*, const char*) override { return false; }
  bool getU32(const char*, uint32_t&) const override { return false; }
  bool setU32(const char*, uint32_t) override { return false; }
  bool getBool(const char*, bool&) const override { return false; }
  bool setBool(const char*, bool) override { return false; }
  bool getI64(const char*, int64_t&) const override { return false; }
  bool setI64(const char*, int64_t) override { return false; }
  bool getBlob(const char*, uint8_t*, size_t, size_t&) const override { return false; }
  bool setBlob(const char*, const uint8_t*, size_t) override { return false; }
  bool erase(const char*) override { return false; }
};

static void test_wifi_details_that_cannot_be_opened_are_not_gone() {
  ClosedStore wifi;
  TEST_ASSERT_FALSE(portal::forgetWifi(wifi));
  TEST_ASSERT_EQUAL(ResetResult::kUnfinished, portal::resetAccess(kv, wifi));
  TEST_ASSERT_EQUAL(ResetResult::kDone, portal::finishReset(kv, kv));
  assertReset();
}

// Another reset may have been cut off before the setup that follows is confirmed.
static void test_the_press_is_needed_until_the_board_has_joined() {
  TEST_ASSERT_FALSE(portal::needsPress(kv));
  portal::resetAccess(kv, kv);
  for (int start = 0; start < 3; start++) {
    TEST_ASSERT_EQUAL(ResetResult::kNone, portal::finishReset(kv, kv));
    TEST_ASSERT_TRUE(portal::needsPress(kv));
  }
  kv.failWrites = true;
  TEST_ASSERT_FALSE(portal::setupDone(kv));
  powerBack();
  TEST_ASSERT_TRUE(portal::needsPress(kv));
  TEST_ASSERT_TRUE(portal::setupDone(kv));
  TEST_ASSERT_TRUE(portal::setupDone(kv));  // and at every later start: nothing to write
  portal::forgetWifi(kv);                   // "Forget Wi-Fi" on the dashboard
  TEST_ASSERT_FALSE(portal::needsPress(kv));
}

static void test_a_failed_second_reset_still_needs_the_press() {
  portal::resetAccess(kv, kv);  // and nobody has done the setup yet
  kv.failOnce = kv.writes + 1;  // only the password's erase fails
  TEST_ASSERT_EQUAL(ResetResult::kFailed, portal::resetAccess(kv, kv));
  powerBack();
  TEST_ASSERT_TRUE(portal::needsPress(kv));
}

// Saved details end the reset too: a board whose password is in the firmware stores none that
// would tell a leftover mark apart.
static void test_new_wifi_details_remove_a_leftover_mark() {
  kv.setU32("reset_begun", 0);
  auth::PasswordStore::eraseStored(kv);
  portal::WifiStore wifi(kv, &kv);
  TEST_ASSERT_TRUE(wifi.saveWifi("Home", "wifi password"));
  TEST_ASSERT_TRUE(portal::needsPress(kv));
  TEST_ASSERT_EQUAL(ResetResult::kNone, portal::finishReset(kv, kv));
  TEST_ASSERT_TRUE(wifiSaved());
}

// The mark can stay behind: flash fault, or older firmware (rollback) that doesn't know it.
static void test_a_leftover_mark_never_removes_a_newer_password() {
  kv.failAfter = kv.writes + 3;
  portal::resetAccess(kv, kv);
  powerBack();
  // As older firmware would do it.
  TEST_ASSERT_TRUE(passwords().setInitial(kNew, nullptr));
  portal::WifiStore(kv).saveWifi("Home", "wifi password");
  assertSetUpAgain();
  assertSetUpAgain();  // and the mark is gone
}

static void test_a_board_without_a_password_is_reset_too() {
  kv = MemKvStore{};
  portal::WifiStore(kv).saveWifi("Home", "wifi password");
  TEST_ASSERT_EQUAL(ResetResult::kDone, portal::resetAccess(kv, kv));
  TEST_ASSERT_TRUE(portal::needsPress(kv));
  TEST_ASSERT_FALSE(wifiSaved());
  TEST_ASSERT_EQUAL(ResetResult::kDone, portal::resetAccess(kv, kv));  // nothing there: fine
  setUpAgain();
  assertSetUpAgain();
}

static void test_mistyped_first_password_is_reset_before_wifi_joined() {
  kv = MemKvStore{};
  auth::PasswordStore first = passwords();
  first.setInitial(kOld, nullptr);  // setup not finished: may still be retyped
  TEST_ASSERT_EQUAL(ResetResult::kDone, portal::resetAccess(kv, kv));
  TEST_ASSERT_TRUE(passwords().mustChange());
  TEST_ASSERT_FALSE(passwords().verify("admin", kOld));
  uint32_t mark;
  TEST_ASSERT_FALSE(kv.getU32(auth::PasswordStore::kInitialKey, mark));
}

// Built from source with real values in src/secrets.h: back to those, as at its first start.
static void test_passwords_from_the_firmware() {
  portal::resetAccess(kv, kv);
  auth::PasswordStore strong = passwords("initial-secret-123");
  TEST_ASSERT_TRUE(strong.verify("admin", "initial-secret-123"));
  TEST_ASSERT_FALSE(strong.verify("admin", kOld));
  TEST_ASSERT_FALSE(strong.canSetInitial());
  for (const char* weak : {"", "short", auth::kPlaceholderPassword}) {
    auth::PasswordStore s = passwords(weak);
    TEST_ASSERT_FALSE(s.verify("admin", weak));
    TEST_ASSERT_TRUE(s.verify("admin", std::string(s.setupCode()).c_str()));
  }
  TEST_ASSERT_TRUE(portal::loadWifi(kv, "Built in", "wifi password").inFirmware);
}

static bool anyKeyStored() {
  static FakeClock clock;
  return auth::ReadKey(kv, clock).exists() || auth::PauseKey(kv, clock).exists();
}

static void makeKeys() {
  static FakeClock clock;
  char key[auth::RandomKey::kLength + 1];
  TEST_ASSERT_TRUE(auth::ReadKey(kv, clock).make(fakeRandom, key));
  TEST_ASSERT_TRUE(auth::PauseKey(kv, clock).make(fakeRandom, key));
}

// Whatever fails or is cut off: no setup network opens, and no password is gone, with an old key left.
static void test_the_keys_go_before_the_password() {
  makeKeys();
  TEST_ASSERT_EQUAL(ResetResult::kDone, portal::resetAccess(kv, kv));
  TEST_ASSERT_FALSE(anyKeyStored());
  assertReset();
  for (const bool cut : {true, false}) {
    for (size_t at = 0; at < 14; at++) {
      configure();
      makeKeys();
      (cut ? kv.failAfter : kv.failOnce) = kv.writes + at;
      const ResetResult r = portal::resetAccess(kv, kv);
      kv.restart();
      if (!wifiSaved() || !passwords().verify("admin", kOld)) TEST_ASSERT_FALSE(anyKeyStored());
      powerBack();
      if (r == ResetResult::kFailed && !cut) {
        assertUntouched();
        continue;
      }
      if (portal::finishReset(kv, kv) == ResetResult::kNone && passwords().verify("admin", kOld)) continue;
      TEST_ASSERT_FALSE(anyKeyStored());
      assertReset();
    }
  }
}

int main() {
  UNITY_BEGIN();
  RUN_TEST(test_one_hold_resets_wifi_address_and_password);
  RUN_TEST(test_a_normal_start_resets_nothing);
  RUN_TEST(test_power_cut_after_every_write_is_finished_at_the_next_start);
  RUN_TEST(test_power_cut_while_finishing_is_finished_too);
  RUN_TEST(test_flash_that_takes_no_writes_changes_nothing);
  RUN_TEST(test_password_that_cannot_be_erased_changes_nothing);
  RUN_TEST(test_any_single_failed_write_never_leaves_setup_open_with_the_old_password);
  RUN_TEST(test_wifi_that_cannot_be_erased_is_unfinished);
  RUN_TEST(test_a_failed_erase_never_looks_like_a_reset);
  RUN_TEST(test_wifi_details_that_cannot_be_opened_are_not_gone);
  RUN_TEST(test_the_press_is_needed_until_the_board_has_joined);
  RUN_TEST(test_a_failed_second_reset_still_needs_the_press);
  RUN_TEST(test_new_wifi_details_remove_a_leftover_mark);
  RUN_TEST(test_a_leftover_mark_never_removes_a_newer_password);
  RUN_TEST(test_a_board_without_a_password_is_reset_too);
  RUN_TEST(test_mistyped_first_password_is_reset_before_wifi_joined);
  RUN_TEST(test_passwords_from_the_firmware);
  RUN_TEST(test_the_keys_go_before_the_password);
  return UNITY_END();
}
