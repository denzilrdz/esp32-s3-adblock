// Tests for lib/core/portal/reset: holding BOOT removes the Wi-Fi details, a static IP and
// the dashboard password, whatever write fails or the power is cut after.

#include <unity.h>

#include <cstring>
#include <string>

#include "auth/auth.h"
#include "config/static_ip.h"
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
}

static void assertUntouched() {
  TEST_ASSERT_TRUE(passwords().verify("admin", kOld));
  TEST_ASSERT_FALSE(passwords().canSetInitial());
  TEST_ASSERT_TRUE(wifiSaved());
  TEST_ASSERT_EQUAL_STRING("static", ipMode().c_str());
}

// Like the first start: setup network, new password, and nothing old gets in.
static void assertReset() {
  auth::PasswordStore s = passwords();
  TEST_ASSERT_FALSE(s.verify("admin", kOld));
  TEST_ASSERT_FALSE(s.verify("admin", ""));
  TEST_ASSERT_FALSE(s.verify("admin", auth::kPlaceholderPassword));
  TEST_ASSERT_TRUE(s.canSetInitial());
  TEST_ASSERT_FALSE(wifiSaved());
  TEST_ASSERT_EQUAL_STRING("dhcp", ipMode().c_str());
  char url[64];
  TEST_ASSERT_TRUE(kv.getString("bl_url", url, sizeof(url)));
}

static void setUpAgain() {
  auth::PasswordStore s = passwords();
  TEST_ASSERT_TRUE(s.setInitial(kNew, nullptr));
  portal::WifiStore wifi(kv);
  TEST_ASSERT_TRUE(wifi.saveWifi("Home", "wifi password"));
  TEST_ASSERT_TRUE(s.lockInitial());
}

static void assertSetUpAgain() {
  TEST_ASSERT_EQUAL(ResetResult::kNone, portal::finishReset(kv, kv));
  TEST_ASSERT_TRUE(passwords().verify("admin", kNew));
  TEST_ASSERT_TRUE(wifiSaved());
}

void setUp() {
  fakeRandom = FakeRandom{};
  configure();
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
  TEST_ASSERT_GREATER_THAN(5, steps);
  for (size_t cut = 0; cut <= steps; cut++) {
    configure();
    kv.failAfter = kv.writes + cut;
    portal::resetAccess(kv, kv);
    // As it lies in flash: setup never opens while the old password is still there.
    if (!wifiSaved()) TEST_ASSERT_FALSE(passwords().verify("admin", kOld));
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
  for (size_t first = 1; first < 8; first++) {
    for (size_t second = 0; second < 8; second++) {
      configure();
      kv.failAfter = kv.writes + first;
      portal::resetAccess(kv, kv);
      kv.failAfter = kv.writes + second;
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
  kv.failOnce = kv.writes + 1;  // the marker is written, the password stays
  TEST_ASSERT_EQUAL(ResetResult::kFailed, portal::resetAccess(kv, kv));
  assertUntouched();
  // Reported as failed, so it must not happen by itself weeks later.
  TEST_ASSERT_EQUAL(ResetResult::kNone, portal::finishReset(kv, kv));
  assertUntouched();
  TEST_ASSERT_EQUAL(ResetResult::kDone, portal::resetAccess(kv, kv));  // hold again
  assertReset();
}

static void test_any_single_failed_write_never_leaves_setup_open_with_the_old_password() {
  for (size_t bad = 0; bad < 8; bad++) {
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
  kv.failAfter = kv.writes + 2;  // the marker and the password
  TEST_ASSERT_EQUAL(ResetResult::kUnfinished, portal::resetAccess(kv, kv));
  TEST_ASSERT_TRUE(wifiSaved());
  TEST_ASSERT_TRUE(passwords().mustChange());
  TEST_ASSERT_EQUAL(ResetResult::kUnfinished, portal::finishReset(kv, kv));
  powerBack();
  TEST_ASSERT_EQUAL(ResetResult::kDone, portal::finishReset(kv, kv));
  assertReset();
}

// The mark can stay behind: flash fault, or older firmware (rollback) that doesn't know it.
static void test_a_leftover_mark_never_removes_a_newer_password() {
  kv.failAfter = kv.writes + 2;
  portal::resetAccess(kv, kv);
  powerBack();
  setUpAgain();
  assertSetUpAgain();
  assertSetUpAgain();  // and the mark is gone
}

static void test_a_board_without_a_password_is_reset_too() {
  kv = MemKvStore{};
  portal::WifiStore(kv).saveWifi("Home", "wifi password");
  TEST_ASSERT_EQUAL(ResetResult::kDone, portal::resetAccess(kv, kv));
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
  RUN_TEST(test_a_leftover_mark_never_removes_a_newer_password);
  RUN_TEST(test_a_board_without_a_password_is_reset_too);
  RUN_TEST(test_mistyped_first_password_is_reset_before_wifi_joined);
  RUN_TEST(test_passwords_from_the_firmware);
  return UNITY_END();
}
