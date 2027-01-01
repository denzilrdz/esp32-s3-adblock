// Tests for lib/core/util: CRC-32, byte helpers, civil time conversion, Wi-Fi scan list
// and the boot-time Wi-Fi join retry policy.

#include <unity.h>

#include <algorithm>
#include <cstring>
#include <initializer_list>
#include <string>

#include <utility>
#include <vector>
#include "fakes/fake_clock.h"
#include "util/button_hold.h"
#include "util/bytes.h"
#include "util/ca_bundle.h"
#include "util/cert_time.h"
#include "util/civil_time.h"
#include "util/crc32.h"
#include "util/held_lock.h"
#include "util/net.h"
#include "util/send_deadline.h"
#include "util/sha256.h"
#include "util/upload_limit.h"
#include "util/wifi_join.h"
#include "util/wifi_scan.h"
#include "util/write_pacer.h"

void setUp() {}
void tearDown() {}

struct FakeLockable {
  bool tryLock(uint32_t) {
    if (locked) return false;
    return locked = true;
  }
  void unlock() {
    TEST_ASSERT_TRUE(locked);  // FreeRTOS asserts when a mutex is given twice
    locked = false;
  }
  bool locked = false;
};

static void test_held_lock_is_released_on_every_way_out() {
  FakeLockable m;
  {
    util::HeldLock<FakeLockable> upload(m);
    upload.release();  // aborted before it started
    TEST_ASSERT_FALSE(upload.held());
    TEST_ASSERT_TRUE(upload.acquire(0));
    TEST_ASSERT_TRUE(upload.held());
    TEST_ASSERT_TRUE(m.locked);
    upload.release();  // end...
    upload.release();  // ...then aborted: the client left before the reply
    TEST_ASSERT_FALSE(upload.held());
    TEST_ASSERT_FALSE(m.locked);
    TEST_ASSERT_TRUE(upload.acquire(0));  // neither end nor aborted came: no self-deadlock
    TEST_ASSERT_TRUE(upload.acquire(0));
  }
  TEST_ASSERT_FALSE(m.locked);
}

static void test_held_lock_never_releases_somebody_elses_lock() {
  FakeLockable m;
  m.locked = true;  // the maintenance task is updating
  {
    util::HeldLock<FakeLockable> upload(m);
    TEST_ASSERT_FALSE(upload.acquire(0));
    TEST_ASSERT_FALSE(upload.held());
    upload.release();
  }
  TEST_ASSERT_TRUE(m.locked);
}

static void test_crc32_matches_zlib_check_value() {
  const char* s = "123456789";  // standard CRC-32 check input
  TEST_ASSERT_EQUAL_HEX32(0xCBF43926u, util::crc32(reinterpret_cast<const uint8_t*>(s), 9));
}

static void test_crc32_incremental_equals_one_shot() {
  const char* s = "The quick brown fox jumps over the lazy dog";
  const auto* p = reinterpret_cast<const uint8_t*>(s);
  const size_t n = strlen(s);
  uint32_t c = util::crc32Update(0, p, 10);
  c = util::crc32Update(c, p + 10, n - 10);
  TEST_ASSERT_EQUAL_HEX32(util::crc32(p, n), c);
  TEST_ASSERT_EQUAL_HEX32(0x414FA339u, c);
}

static void test_crc32_empty_is_zero() {
  TEST_ASSERT_EQUAL_HEX32(0, util::crc32(nullptr, 0));
}

static void test_byte_helpers_round_trip() {
  uint8_t b[8];
  util::writeU16Be(b, 0xBEEF);
  TEST_ASSERT_EQUAL_HEX8(0xBE, b[0]);
  TEST_ASSERT_EQUAL_HEX16(0xBEEF, util::readU16Be(b));
  util::writeU32Be(b, 0x01020304);
  TEST_ASSERT_EQUAL_HEX8(0x01, b[0]);
  TEST_ASSERT_EQUAL_HEX32(0x01020304, util::readU32Be(b));
  util::writeU64Le(b, 0x1122334455667788ull);
  TEST_ASSERT_EQUAL_HEX8(0x88, b[0]);
  TEST_ASSERT_TRUE(util::readU64Le(b) == 0x1122334455667788ull);
}

static void test_civil_epoch_and_utc_offset() {
  util::CivilTime t = util::civilFromUnix(0, 0);
  TEST_ASSERT_EQUAL(1970, t.year);
  TEST_ASSERT_EQUAL(1, t.month);
  TEST_ASSERT_EQUAL(1, t.day);
  // 2026-10-14 20:30:00 UTC == 2026-10-15 02:00:00 at UTC+05:30
  const int64_t unixSeconds = 1792009800;
  t = util::civilFromUnix(unixSeconds, 19800);
  TEST_ASSERT_EQUAL(2026, t.year);
  TEST_ASSERT_EQUAL(10, t.month);
  TEST_ASSERT_EQUAL(15, t.day);
  TEST_ASSERT_EQUAL(2, t.hour);
  TEST_ASSERT_EQUAL(0, t.minute);
  TEST_ASSERT_EQUAL_UINT32(20261015u, t.dateKey());
}

static void test_civil_round_trip_including_leap_day() {
  util::CivilTime t;
  t.year = 2028;
  t.month = 2;
  t.day = 29;
  t.hour = 23;
  t.minute = 59;
  t.second = 59;
  const int64_t u = util::unixFromCivil(t, 19800);
  util::CivilTime back = util::civilFromUnix(u, 19800);
  TEST_ASSERT_EQUAL(2028, back.year);
  TEST_ASSERT_EQUAL(2, back.month);
  TEST_ASSERT_EQUAL(29, back.day);
  TEST_ASSERT_EQUAL(23, back.hour);
  TEST_ASSERT_EQUAL(59, back.second);
  back = util::civilFromUnix(u + 1, 19800);
  TEST_ASSERT_EQUAL(3, back.month);
  TEST_ASSERT_EQUAL(1, back.day);
}

static std::string hex(const uint8_t* p, size_t n) {
  static const char* d = "0123456789abcdef";
  std::string s;
  for (size_t i = 0; i < n; i++) {
    s += d[p[i] >> 4];
    s += d[p[i] & 15];
  }
  return s;
}

// Expected values computed with Python's hashlib/hmac (and RFC 4231 / RFC 7914).
static void test_sha256_vectors() {
  uint8_t out[32];
  util::sha256(reinterpret_cast<const uint8_t*>("abc"), 3, out);
  TEST_ASSERT_EQUAL_STRING("ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad",
                           hex(out, 32).c_str());
  std::string a(1000, 'a');  // multi-block, streamed in odd chunks
  util::Sha256 s;
  for (size_t i = 0; i < a.size(); i += 7)
    s.update(reinterpret_cast<const uint8_t*>(a.data() + i), std::min<size_t>(7, a.size() - i));
  s.finish(out);
  TEST_ASSERT_EQUAL_STRING("41edece42d63e8d9bf515a9ba6932e1c20cbc9f5a5d134645adb5db1b9737ea3",
                           hex(out, 32).c_str());
}

static void test_hmac_sha256_vectors() {
  uint8_t out[32];
  const char* msg = "what do ya want for nothing?";
  util::hmacSha256(reinterpret_cast<const uint8_t*>("Jefe"), 4, reinterpret_cast<const uint8_t*>(msg),
                   strlen(msg), out);
  TEST_ASSERT_EQUAL_STRING("5bdcc146bf60754e6a042426089575c75a003f089d2739839dec58b964ec3843",
                           hex(out, 32).c_str());
  std::string longKey(100, 'k');  // key longer than the block size is hashed first
  util::hmacSha256(reinterpret_cast<const uint8_t*>(longKey.data()), longKey.size(),
                   reinterpret_cast<const uint8_t*>("msg"), 3, out);
  TEST_ASSERT_EQUAL_STRING("bd56a1782c2830e8abc6ed866a57a1230661e650b84c62f7ee3accc5fa5af491",
                           hex(out, 32).c_str());
}

static void test_pbkdf2_sha256_vectors() {
  uint8_t out[64];
  util::pbkdf2Sha256(reinterpret_cast<const uint8_t*>("passwd"), 6, reinterpret_cast<const uint8_t*>("salt"),
                     4, 1, out, 64);
  TEST_ASSERT_EQUAL_STRING(
      "55ac046e56e3089fec1691c22544b605f94185216dde0465e68b9d57c20dacbc49ca9cccf179b645991664b39d77ef317c71b8"
      "45b1e30bd509112041d3a19783",
      hex(out, 64).c_str());
  util::pbkdf2Sha256(reinterpret_cast<const uint8_t*>("password"), 8,
                     reinterpret_cast<const uint8_t*>("salt"), 4, 4096, out, 32);
  TEST_ASSERT_EQUAL_STRING("c5e478d59288c841aa530db6845c4c8d962893a001ce4e11a4963873aa98134a",
                           hex(out, 32).c_str());
}

static void test_constant_time_equal() {
  const uint8_t a[4] = {1, 2, 3, 4}, b[4] = {1, 2, 3, 5};
  TEST_ASSERT_TRUE(util::constantTimeEqual(a, a, 4));
  TEST_ASSERT_FALSE(util::constantTimeEqual(a, b, 4));
}

static util::ScanEntry scan(const char* ssid, int rssi, bool secured = true) {
  using util::WifiSecurity;
  util::ScanEntry e;
  strncpy(e.ssid, ssid, util::kMaxSsidLength);
  e.rssi = rssi;
  e.security = secured ? WifiSecurity::kPsk : WifiSecurity::kOpen;
  return e;
}

static void test_pick_networks_dedupes_sorts_and_drops_hidden() {
  const util::ScanEntry in[] = {scan("home", -70), scan("", -40),     scan("cafe", -50, false),
                                scan("home", -45), scan("work", -80), scan("cafe", -60, false)};
  util::ScanEntry out[8];
  const size_t n = util::pickNetworks(in, 6, out, 8);
  TEST_ASSERT_EQUAL(3, n);
  TEST_ASSERT_EQUAL_STRING("home", out[0].ssid);
  TEST_ASSERT_EQUAL(-45, out[0].rssi);  // the strongest access point for the name wins
  TEST_ASSERT_EQUAL_STRING("cafe", out[1].ssid);
  TEST_ASSERT_EQUAL(static_cast<int>(util::WifiSecurity::kOpen), static_cast<int>(out[1].security));
  TEST_ASSERT_EQUAL_STRING("work", out[2].ssid);
}

static void test_pick_networks_keeps_strongest_within_cap() {
  const util::ScanEntry in[] = {scan("a", -90), scan("b", -60), scan("c", -70), scan("d", -50),
                                scan("e", -60)};
  util::ScanEntry out[3];
  const size_t n = util::pickNetworks(in, 5, out, 3);
  TEST_ASSERT_EQUAL(3, n);
  TEST_ASSERT_EQUAL_STRING("d", out[0].ssid);
  TEST_ASSERT_EQUAL_STRING("b", out[1].ssid);  // ties keep scan order
  TEST_ASSERT_EQUAL_STRING("e", out[2].ssid);
  TEST_ASSERT_EQUAL(0, util::pickNetworks(in, 0, out, 3));
  TEST_ASSERT_EQUAL(0, util::pickNetworks(in, 5, out, 0));
}

static void test_an_open_twin_does_not_hide_the_password() {
  using util::WifiSecurity;
  // A stronger open network with a protected one's name, in both orders.
  const util::ScanEntry strongLast[] = {scan("home", -70), scan("home", -40, false)};
  const util::ScanEntry strongFirst[] = {scan("home", -40, false), scan("home", -70)};
  for (const util::ScanEntry* in : {strongLast, strongFirst}) {
    util::ScanEntry out[3];
    TEST_ASSERT_EQUAL(1, util::pickNetworks(in, 2, out, 3));
    TEST_ASSERT_EQUAL(-40, out[0].rssi);
    TEST_ASSERT_EQUAL(static_cast<int>(WifiSecurity::kPsk), static_cast<int>(out[0].security));
  }
}

static void test_the_strictest_twin_counts() {
  using util::WifiSecurity;
  util::ScanEntry wep = scan("home", -40), out[2];
  wep.security = WifiSecurity::kOther;
  const util::ScanEntry wepFirst[] = {wep, scan("home", -70)}, wepLast[] = {scan("home", -70), wep};
  // Too weak for the list when it comes, but it still marks the name.
  const util::ScanEntry full[] = {scan("home", -80), scan("a", -50), scan("b", -50),
                                  scan("home", -30, false)};
  const struct {
    const util::ScanEntry* in;
    size_t n;
  } cases[] = {{wepFirst, 2}, {wepLast, 2}, {full, 4}};
  for (const auto& c : cases) {
    util::pickNetworks(c.in, c.n, out, 2);
    TEST_ASSERT_EQUAL_STRING("home", out[0].ssid);
    TEST_ASSERT_EQUAL(static_cast<int>(WifiSecurity::kPsk), static_cast<int>(out[0].security));
  }
  util::ScanEntry old = scan("home", -30);
  old.security = WifiSecurity::kOldPsk;
  const util::ScanEntry both[] = {old, scan("home", -70)}, oldAndWep[] = {wep, old};
  util::pickNetworks(both, 2, out, 2);
  TEST_ASSERT_EQUAL(static_cast<int>(WifiSecurity::kPsk), static_cast<int>(out[0].security));
  util::pickNetworks(oldAndWep, 2, out, 2);
  TEST_ASSERT_EQUAL(static_cast<int>(WifiSecurity::kOldPsk), static_cast<int>(out[0].security));
  const util::ScanEntry open = scan("home", -30, false);
  const util::ScanEntry openFirst[] = {open, wep}, openLast[] = {wep, open};
  for (const util::ScanEntry* in : {openFirst, openLast}) {
    util::pickNetworks(in, 2, out, 2);
    TEST_ASSERT_EQUAL(static_cast<int>(WifiSecurity::kOther), static_cast<int>(out[0].security));
  }
}

static void test_security_of_the_scanned_mode() {
  using util::WifiSecurity;
  // By wifi_auth_mode_t; portal.cpp checks at compile time that the numbers still fit.
  const WifiSecurity expected[] = {
      WifiSecurity::kOpen,                                                 // open
      WifiSecurity::kOther,                                                // WEP
      WifiSecurity::kOldPsk,                                               // WPA only
      WifiSecurity::kPsk,    WifiSecurity::kPsk,                           // WPA2, WPA/WPA2
      WifiSecurity::kOther,                                                // enterprise
      WifiSecurity::kPsk,    WifiSecurity::kPsk,   WifiSecurity::kPsk,     // WPA3, WPA2/WPA3, WAPI
      WifiSecurity::kOpen,                                                 // OWE
      WifiSecurity::kOther,                                                // WPA3 enterprise 192
      WifiSecurity::kPsk,    WifiSecurity::kPsk,                           // WPA3 ext
      WifiSecurity::kOther,  WifiSecurity::kOther, WifiSecurity::kOther,   // DPP, enterprise
      WifiSecurity::kOther,  WifiSecurity::kOther, WifiSecurity::kOther};  // and unknown ones
  for (int mode = 0; mode < 19; mode++)
    TEST_ASSERT_EQUAL_MESSAGE(static_cast<int>(expected[mode]), static_cast<int>(util::securityOf(mode)),
                              std::to_string(mode).c_str());
  TEST_ASSERT_EQUAL(static_cast<int>(WifiSecurity::kOther), static_cast<int>(util::securityOf(-1)));
}

static void test_names_on_the_console_have_no_control_bytes() {
  char out[util::kMaxSsidLength + 1];
  TEST_ASSERT_EQUAL_STRING("Caf\xC3\xA9 ?[2J??", util::printableName("Caf\xC3\xA9 \x1B[2J\r\x7F", out));
  TEST_ASSERT_EQUAL_STRING("a??b", util::printableName("a\xC2\x9B"
                                                       "b",
                                                       out));  // CSI as one character
  TEST_ASSERT_EQUAL(util::kMaxSsidLength, strlen(util::printableName(std::string(40, 'x').c_str(), out)));
}

static void test_signal_bars_thresholds() {
  TEST_ASSERT_EQUAL(4, util::signalBars(-30));
  TEST_ASSERT_EQUAL(4, util::signalBars(-55));
  TEST_ASSERT_EQUAL(3, util::signalBars(-56));
  TEST_ASSERT_EQUAL(3, util::signalBars(-67));
  TEST_ASSERT_EQUAL(2, util::signalBars(-75));
  TEST_ASSERT_EQUAL(1, util::signalBars(-76));
}

static int check(size_t ssidLen, const char* pw, util::WifiSecurity sec) {
  return static_cast<int>(util::checkCredentials(ssidLen, pw, strlen(pw), sec));
}

static void test_check_credentials() {
  using util::CredentialCheck;
  using util::WifiSecurity;
  const int ok = static_cast<int>(CredentialCheck::kOk),
            need = static_cast<int>(CredentialCheck::kNeedPassword),
            bad = static_cast<int>(CredentialCheck::kBadPassword),
            name = static_cast<int>(CredentialCheck::kBadName);
  const std::string hex64(64, 'a'), notHex = std::string(63, 'a') + "g", tooLong(65, 'a');
  // Regression: a secured network saved with an empty password never joined and took DNS down.
  TEST_ASSERT_EQUAL(need, check(4, "", WifiSecurity::kPsk));
  TEST_ASSERT_EQUAL(bad, check(4, "short", WifiSecurity::kPsk));
  TEST_ASSERT_EQUAL(ok, check(4, "12345678", WifiSecurity::kPsk));
  TEST_ASSERT_EQUAL(ok, check(4, std::string(63, 'x').c_str(), WifiSecurity::kPsk));
  TEST_ASSERT_EQUAL(ok, check(4, hex64.c_str(), WifiSecurity::kPsk));
  TEST_ASSERT_EQUAL(bad, check(4, notHex.c_str(), WifiSecurity::kPsk));
  TEST_ASSERT_EQUAL(bad, check(4, tooLong.c_str(), WifiSecurity::kPsk));
  TEST_ASSERT_EQUAL(ok, check(4, "", WifiSecurity::kOpen));
  TEST_ASSERT_EQUAL(ok, check(4, "longenough", WifiSecurity::kOpen));  // never thrown away
  TEST_ASSERT_EQUAL(bad, check(4, "short", WifiSecurity::kOpen));
  TEST_ASSERT_EQUAL(need, check(4, "", WifiSecurity::kOther));
  TEST_ASSERT_EQUAL(ok, check(4, "wep13", WifiSecurity::kOther));
  TEST_ASSERT_EQUAL(ok, check(4, "", WifiSecurity::kUnknown));
  TEST_ASSERT_EQUAL(bad, check(4, "short", WifiSecurity::kUnknown));
  TEST_ASSERT_EQUAL(ok, check(4, "longenough", WifiSecurity::kUnknown));
  TEST_ASSERT_EQUAL(name, check(0, "12345678", WifiSecurity::kPsk));
  TEST_ASSERT_EQUAL(name, check(33, "12345678", WifiSecurity::kPsk));
}

static int problemAfter(std::initializer_list<uint16_t> reasons, bool hasPassword = true) {
  util::JoinWatch w;
  w.start();
  for (uint16_t r : reasons) w.onDisconnected(r);
  return static_cast<int>(w.problem(hasPassword, 30000));
}

static void test_join_problem_claims_only_what_the_events_prove() {
  using util::JoinProblem;
  const int password = static_cast<int>(JoinProblem::kPassword),
            missing = static_cast<int>(JoinProblem::kNotFound),
            unclear = static_cast<int>(JoinProblem::kUnclear);
  TEST_ASSERT_EQUAL(password, problemAfter({15, 15}));
  TEST_ASSERT_EQUAL(password, problemAfter({204, 8, 15, 36, 2}));  // our own disconnects don't count
  TEST_ASSERT_EQUAL(unclear, problemAfter({15}));                  // may be a lost frame
  TEST_ASSERT_EQUAL(unclear, problemAfter({15, 15}, false));       // an open network
  TEST_ASSERT_EQUAL(unclear, problemAfter({15, 15, 201}));
  TEST_ASSERT_EQUAL(unclear, problemAfter({15, 15, 205, 205}));
  TEST_ASSERT_EQUAL(unclear, problemAfter({202, 202, 202}));  // also a router that refuses new devices
  TEST_ASSERT_EQUAL(missing, problemAfter({201}));
  TEST_ASSERT_EQUAL(missing, problemAfter({201, 8, 201}, false));
  TEST_ASSERT_EQUAL(unclear, problemAfter({201, 203}));
  // Found, but it doesn't fit. Mixed with anything else (a mesh router that starts) nothing is claimed.
  const int security = static_cast<int>(JoinProblem::kSecurity);
  TEST_ASSERT_EQUAL(security, problemAfter({210}));
  TEST_ASSERT_EQUAL(security, problemAfter({211, 8, 210}, false));
  for (uint16_t r : {15, 201, 202, 212}) TEST_ASSERT_EQUAL(unclear, problemAfter({211, r}));
  TEST_ASSERT_EQUAL(unclear, problemAfter({212, 212}));  // too weak
  TEST_ASSERT_EQUAL(unclear, problemAfter({}));
}

static void test_join_problem_no_address() {
  using util::JoinProblem;
  util::JoinWatch w;
  w.start();
  w.onDisconnected(201);
  w.onAssociated(5000);
  TEST_ASSERT_EQUAL(static_cast<int>(JoinProblem::kNoAddress), static_cast<int>(w.problem(true, 30000)));
  // Joined just before the time ran out: the router may have been about to answer.
  TEST_ASSERT_EQUAL(static_cast<int>(JoinProblem::kUnclear), static_cast<int>(w.problem(true, 14999)));
  // Joined once, so later handshake failures don't mean a wrong password.
  w.start();
  w.onAssociated(5000);
  for (int i = 0; i < 3; i++) w.onDisconnected(15);
  TEST_ASSERT_EQUAL(static_cast<int>(JoinProblem::kUnclear), static_cast<int>(w.problem(true, 30000)));
  w.start();
  TEST_ASSERT_EQUAL(static_cast<int>(JoinProblem::kUnclear), static_cast<int>(w.problem(true, 30000)));
  w.onDisconnected(201);
  TEST_ASSERT_EQUAL(static_cast<int>(JoinProblem::kNotFound), static_cast<int>(w.problem(true, 30000)));
}

static void test_join_never_joined_opens_portal_at_once() {
  // New or mistyped credentials: the wrong-password flow is unchanged.
  util::JoinRetryPolicy policy(false);
  TEST_ASSERT_EQUAL(static_cast<int>(util::JoinAction::kSetupPortal), static_cast<int>(policy.onFailure()));
}

static void test_join_known_network_never_opens_portal() {
  // Router down, booting, or a mesh node failing handshakes (reason 15/204) for an hour:
  // a known network is always retried, never the setup portal and its restart loop.
  util::JoinRetryPolicy policy(true);
  for (int i = 0; i < 1000; i++)
    TEST_ASSERT_EQUAL(static_cast<int>(util::JoinAction::kRetry), static_cast<int>(policy.onFailure()));
}

static void test_join_retry_delay_backs_off_to_30s() {
  util::JoinRetryPolicy policy(true);
  const uint32_t expected[] = {5000, 10000, 20000, 30000, 30000};
  for (uint32_t want : expected) {
    policy.onFailure();
    TEST_ASSERT_EQUAL_UINT32(want, policy.retryDelayMs());
  }
  for (int i = 0; i < 100; i++) policy.onFailure();
  TEST_ASSERT_EQUAL_UINT32(util::JoinRetryPolicy::kMaxDelayMs, policy.retryDelayMs());
}

static void test_wifi_supervisor_retries_with_backoff() {
  // Regression: a running board left offline after a Deco reboot (the core's auto-reconnect
  // gave up); now it retries 10 s after the drop, 20 s later, then every 30 s.
  util::WifiSupervisor sup;
  const int none = static_cast<int>(util::WifiAction::kNone);
  TEST_ASSERT_FALSE(sup.tick(true, true, 1000).cameBack);
  util::WifiStep st = sup.tick(false, false, 2000);
  TEST_ASSERT_TRUE(st.wentDown);
  TEST_ASSERT_EQUAL(none, static_cast<int>(st.action));
  std::vector<uint32_t> retries;
  for (uint32_t t = 4000; t <= 2000 + 130000; t += 2000) {
    st = sup.tick(false, false, t);
    if (st.action == util::WifiAction::kReconnect) {
      TEST_ASSERT_EQUAL_UINT32(retries.size() + 1, st.attempt);
      retries.push_back(t - 2000);  // ms since the drop
    } else {
      TEST_ASSERT_EQUAL(none, static_cast<int>(st.action));
    }
  }
  const std::vector<uint32_t> want = {10000, 30000, 60000, 90000, 120000};
  TEST_ASSERT_EQUAL(want.size(), retries.size());
  for (size_t i = 0; i < want.size(); i++) TEST_ASSERT_EQUAL_UINT32(want[i], retries[i]);
}

static void test_wifi_supervisor_reports_recovery_and_resets() {
  util::WifiSupervisor sup;
  sup.tick(false, false, 0);
  sup.tick(false, false, 10000);  // retry 1
  util::WifiStep st = sup.tick(true, true, 25000);
  TEST_ASSERT_TRUE(st.cameBack);
  TEST_ASSERT_EQUAL_UINT32(25000, st.downMs);
  TEST_ASSERT_EQUAL_UINT32(1, st.attempt);
  TEST_ASSERT_FALSE(sup.down());
  // A new outage starts the backoff again from 10 s.
  TEST_ASSERT_TRUE(sup.tick(false, false, 100000).wentDown);
  TEST_ASSERT_EQUAL(static_cast<int>(util::WifiAction::kNone),
                    static_cast<int>(sup.tick(false, false, 108000).action));
  st = sup.tick(false, false, 110000);
  TEST_ASSERT_EQUAL(static_cast<int>(util::WifiAction::kReconnect), static_cast<int>(st.action));
  TEST_ASSERT_EQUAL_UINT32(1, st.attempt);
}

static void test_wifi_supervisor_reboots_after_10_min_across_millis_wrap() {
  util::WifiSupervisor sup;
  const uint32_t t0 = 0xFFFFFFFFu - 60000;  // millis() wraps during the outage
  sup.tick(false, false, t0);
  util::WifiStep st;
  for (uint32_t dt = 2000; dt < util::WifiSupervisor::kRebootAfterMs; dt += 2000) {
    st = sup.tick(false, false, t0 + dt);
    TEST_ASSERT_NOT_EQUAL(static_cast<int>(util::WifiAction::kReboot), static_cast<int>(st.action));
  }
  st = sup.tick(false, false, t0 + util::WifiSupervisor::kRebootAfterMs);
  TEST_ASSERT_EQUAL(static_cast<int>(util::WifiAction::kReboot), static_cast<int>(st.action));
}

static void test_wifi_supervisor_counts_only_an_outage_without_a_break() {
  util::WifiSupervisor s;
  uint32_t now = 0;
  for (int i = 0; i < 20; i++) {  // 9 minutes down, one look with Wi-Fi, and again
    for (int k = 0; k < 270; k++)
      TEST_ASSERT_TRUE(s.tick(false, false, now += 2000).action != util::WifiAction::kReboot);
    s.tick(true, true, now += 2000);
  }
}

static void test_wifi_supervisor_waits_for_dhcp_before_retrying() {
  // A mesh router that is still starting took 16 s to hand out an address: a retry
  // during that wait would restart the join and throw the progress away.
  util::WifiSupervisor sup;
  const int none = static_cast<int>(util::WifiAction::kNone);
  const int retry = static_cast<int>(util::WifiAction::kReconnect);
  sup.tick(false, false, 0);                        // dropped
  util::WifiStep st = sup.tick(false, true, 8000);  // associated, no IP yet
  TEST_ASSERT_EQUAL(none, static_cast<int>(st.action));
  st = sup.tick(false, true, 10000);  // retry due, held: 2 s into DHCP
  TEST_ASSERT_TRUE(st.heldForDhcp);
  TEST_ASSERT_EQUAL(none, static_cast<int>(st.action));
  st = sup.tick(false, true, 36000);  // still within 30 s of the association
  TEST_ASSERT_TRUE(st.heldForDhcp);
  st = sup.tick(false, true, 38000);  // 30 s without an address: retry now
  TEST_ASSERT_FALSE(st.heldForDhcp);
  TEST_ASSERT_EQUAL(retry, static_cast<int>(st.action));
  TEST_ASSERT_EQUAL_UINT32(1, st.attempt);
}

static void test_wifi_supervisor_dhcp_grace_restarts_with_each_association() {
  util::WifiSupervisor sup;
  const int retry = static_cast<int>(util::WifiAction::kReconnect);
  sup.tick(false, false, 0);
  sup.tick(false, true, 2000);   // associated...
  sup.tick(false, false, 6000);  // ...and dropped again before DHCP finished
  util::WifiStep st = sup.tick(false, false, 10000);
  TEST_ASSERT_EQUAL(retry, static_cast<int>(st.action));  // not associated: no hold
  sup.tick(false, true, 50000);                           // a new association gets its own 30 s
  st = sup.tick(false, true, 72000);
  TEST_ASSERT_TRUE(st.heldForDhcp);
  st = sup.tick(false, true, 80000);
  TEST_ASSERT_EQUAL(retry, static_cast<int>(st.action));
}

static void test_wifi_supervisor_ip_loss_without_disassociation_gets_dhcp_grace() {
  util::WifiSupervisor sup;
  sup.tick(true, true, 0);
  TEST_ASSERT_TRUE(sup.tick(false, true, 100000).wentDown);
  TEST_ASSERT_TRUE(sup.tick(false, true, 110000).heldForDhcp);
  TEST_ASSERT_TRUE(sup.tick(false, true, 129000).heldForDhcp);
  TEST_ASSERT_EQUAL(static_cast<int>(util::WifiAction::kReconnect),
                    static_cast<int>(sup.tick(false, true, 130000).action));
}

static void test_wifi_supervisor_dhcp_hold_never_blocks_the_reboot() {
  util::WifiSupervisor sup;
  sup.tick(false, false, 0);
  util::WifiStep st;
  // Associated but never given an address: retries every 30 s, then the reboot.
  for (uint32_t t = 2000; t < util::WifiSupervisor::kRebootAfterMs; t += 2000) st = sup.tick(false, true, t);
  st = sup.tick(false, true, util::WifiSupervisor::kRebootAfterMs);
  TEST_ASSERT_EQUAL(static_cast<int>(util::WifiAction::kReboot), static_cast<int>(st.action));
}

static void test_send_with_deadline_sends_everything_in_pieces() {
  FakeClock clock;
  std::string out;
  const std::string page(46000, 'p');
  const util::SendResult r =
      util::sendWithDeadline(page.size(), 1436, 20000, clock, [&](size_t off, size_t n) {
        out.append(page, off, n);
        clock.advanceMs(5);  // a normal client
        return true;
      });
  TEST_ASSERT_TRUE(r.complete);
  TEST_ASSERT_EQUAL(page.size(), r.sent);
  TEST_ASSERT_TRUE(out == page);
}

static void test_send_with_deadline_gives_up_on_a_trickling_reader() {
  // Each piece "succeeds" after 1 s (the client reads a little, so the library's own
  // retry never gives up): the overall budget must end it.
  FakeClock clock;
  int pieces = 0;
  const util::SendResult r = util::sendWithDeadline(46000, 1436, 20000, clock, [&](size_t, size_t) {
    clock.advanceMs(1000);
    pieces++;
    return true;
  });
  TEST_ASSERT_FALSE(r.complete);
  TEST_ASSERT_EQUAL(21, pieces);  // budget checked before each piece: 0..20 s
  TEST_ASSERT_TRUE(r.sent < 46000);
}

static void test_send_with_deadline_stops_when_the_connection_goes() {
  FakeClock clock;
  int calls = 0;
  const util::SendResult r = util::sendWithDeadline(10000, 1000, 20000, clock, [&](size_t, size_t) {
    return ++calls < 3;  // third write fails
  });
  TEST_ASSERT_FALSE(r.complete);
  TEST_ASSERT_EQUAL(2000, r.sent);
  TEST_ASSERT_FALSE(util::sendWithDeadline(10, 0, 1000, clock, [](size_t, size_t) { return true; }).complete);
  TEST_ASSERT_TRUE(util::sendWithDeadline(0, 100, 1000, clock, [](size_t, size_t) { return true; }).complete);
}

// Writes a file of `blocks` flash blocks, each arriving after gapMs of network time and
// taking writeMs to write. Checks what WritePacer promises on the way.
struct PacedRun {
  uint64_t elapsedMs = 0;
  uint64_t sleptMs = 0;
  uint32_t longestSleepMs = 0;
  uint32_t sleeps = 0;
};
static PacedRun pacedRun(int blocks, uint32_t gapMs, uint32_t writeMs, FakeClock& clock) {
  util::WritePacer pacer;
  PacedRun r;
  const uint64_t start = clock.monotonicMs();
  for (int i = 0; i < blocks; i++) {
    clock.advanceMs(gapMs);
    const bool ok = pacer.run(
        clock,
        [&] {
          clock.advanceMs(writeMs);
          return true;
        },
        [&](uint32_t ms) {
          clock.advanceMs(ms);
          r.sleptMs += ms;
          r.longestSleepMs = std::max(r.longestSleepMs, ms);
          r.sleeps++;
        });
    TEST_ASSERT_TRUE(ok);  // passes on what write() returned
  }
  r.elapsedMs = clock.monotonicMs() - start;
  return r;
}

static void test_write_pacer_gives_the_cpus_half_the_time() {
  FakeClock clock;
  // The largest list (900k names, 943 blocks of 4 KB) over a fast link, measured at
  // about 40 ms per block on the board (2026-12).
  PacedRun r = pacedRun(943, 0, 40, clock);
  TEST_ASSERT_EQUAL(942 * 40, r.sleptMs);
  TEST_ASSERT_EQUAL(942, r.sleeps);  // between all blocks: never two erases in a row
  TEST_ASSERT_TRUE(r.elapsedMs < 80000);
  // Flash three times slower still fits the 5-minute limits.
  r = pacedRun(943, 0, 120, clock);
  TEST_ASSERT_TRUE(r.elapsedMs < 240000);
  TEST_ASSERT_EQUAL(util::WritePacer::kMaxSleepMs, r.longestSleepMs);  // in small steps
}

static void test_write_pacer_ignores_fast_writes_but_adds_them_up() {
  FakeClock clock;
  TEST_ASSERT_EQUAL(0, pacedRun(1000, 0, 0, clock).sleeps);  // only filled a buffer
  TEST_ASSERT_EQUAL(0, pacedRun(2, 0, util::WritePacer::kMinSleepMs - 1, clock).sleeps);
  TEST_ASSERT_EQUAL(1000, pacedRun(1001, 0, 1, clock).sleptMs);
}

static void test_write_pacer_counts_time_waiting_for_the_network() {
  FakeClock clock;
  TEST_ASSERT_EQUAL(0, pacedRun(500, 40, 40, clock).sleeps);          // slow link: no slower
  TEST_ASSERT_EQUAL(499 * 10, pacedRun(500, 30, 40, clock).sleptMs);  // only the rest
}

static void test_write_pacer_does_not_save_up_waiting_time() {
  FakeClock clock;
  util::WritePacer pacer;
  uint32_t slept = 0;
  const auto write = [&] {
    clock.advanceMs(40);
    return true;
  };
  const auto sleep = [&](uint32_t ms) {
    clock.advanceMs(ms);
    slept += ms;
  };
  pacer.run(clock, write, sleep);
  clock.advanceMs(60000);
  pacer.run(clock, write, sleep);
  TEST_ASSERT_EQUAL(0, slept);
  pacer.run(clock, write, sleep);
  TEST_ASSERT_EQUAL(40, slept);
}

static void test_write_pacer_caps_the_rest_after_one_very_slow_write() {
  FakeClock clock;
  const PacedRun r = pacedRun(2, 0, 30000, clock);
  TEST_ASSERT_EQUAL(util::WritePacer::kMaxOwedMs, r.sleptMs);
  TEST_ASSERT_EQUAL(util::WritePacer::kMaxSleepMs, r.longestSleepMs);
}

static void test_write_pacer_counts_oversleeping_and_always_returns() {
  FakeClock clock;
  util::WritePacer pacer;
  int sleeps = 0;
  const auto write = [&] {
    clock.advanceMs(200);
    return 7;
  };
  const auto oversleep = [&](uint32_t) {
    clock.advanceMs(200);  // a busier task ran meanwhile
    sleeps++;
  };
  TEST_ASSERT_EQUAL(7, pacer.run(clock, write, oversleep));
  pacer.run(clock, write, oversleep);
  TEST_ASSERT_EQUAL(1, sleeps);
  sleeps = 0;
  pacer.run(clock, write, [&](uint32_t) { sleeps++; });  // a sleep that takes no time
  TEST_ASSERT_EQUAL(200 / util::WritePacer::kMaxSleepMs, sleeps);
}

static void test_write_pacer_survives_a_clock_wrap() {
  FakeClock clock;
  clock.advanceMs(UINT64_MAX - clock.monotonicMs() - 1000);  // wraps in one second
  const PacedRun r = pacedRun(100, 0, 40, clock);
  TEST_ASSERT_TRUE(clock.monotonicMs() < 100000);  // it did wrap
  TEST_ASSERT_EQUAL(99 * 40, r.sleptMs);
}

static void test_send_all_handles_partial_sends() {
  FakeClock clock;
  std::string out;
  const std::string msg(4098, 'm');
  const util::SendResult r = util::sendAllWithDeadline(msg.size(), 1000, clock, [&](size_t off, size_t n) {
    const size_t take = n < 1000 ? n : 1000;  // the socket queues at most 1000 bytes
    out.append(msg, off, take);
    return static_cast<long>(take);
  });
  TEST_ASSERT_TRUE(r.complete);
  TEST_ASSERT_TRUE(out == msg);
}

static void test_send_all_gives_up_on_a_trickling_reader() {
  // The TCP/53 attack: every send() queues a few bytes just before SO_SNDTIMEO (500 ms)
  // fires. Without an overall budget this ran past the 5 s task watchdog.
  FakeClock clock;
  int calls = 0;
  const util::SendResult r = util::sendAllWithDeadline(4098, 1000, clock, [&](size_t, size_t) {
    clock.advanceMs(450);
    calls++;
    return 20L;
  });
  TEST_ASSERT_FALSE(r.complete);
  TEST_ASSERT_EQUAL(3, calls);  // 0, 450, 900 ms; stopped before the call at 1350 ms
  TEST_ASSERT_TRUE(clock.monotonicMs() < 5000);
}

static void test_send_all_stops_on_error_and_accepts_empty() {
  FakeClock clock;
  int calls = 0;
  util::SendResult r =
      util::sendAllWithDeadline(100, 1000, clock, [&](size_t, size_t) { return ++calls == 1 ? 10L : -1L; });
  TEST_ASSERT_FALSE(r.complete);
  TEST_ASSERT_EQUAL(10, r.sent);
  r = util::sendAllWithDeadline(100, 1000, clock, [](size_t, size_t) { return 0L; });
  TEST_ASSERT_FALSE(r.complete);
  TEST_ASSERT_TRUE(util::sendAllWithDeadline(0, 1000, clock, [](size_t, size_t) { return -1L; }).complete);
}

static uint32_t hostIp(uint8_t a, uint8_t b, uint8_t c, uint8_t d) {
  return static_cast<uint32_t>(a) << 24 | static_cast<uint32_t>(b) << 16 | static_cast<uint32_t>(c) << 8 | d;
}

static void test_private_ipv4_ranges() {
  // Answered: RFC 1918, loopback, link-local, at both edges of each range.
  for (uint32_t ip :
       {hostIp(10, 0, 0, 0), hostIp(10, 255, 255, 255), hostIp(172, 16, 0, 0), hostIp(172, 31, 255, 255),
        hostIp(192, 168, 0, 0), hostIp(192, 168, 68, 104), hostIp(192, 168, 255, 255), hostIp(127, 0, 0, 1),
        hostIp(169, 254, 0, 1), hostIp(169, 254, 255, 255)})
    TEST_ASSERT_TRUE(util::isPrivateIpv4(ip));
  // Refused: everything else, including the neighbours of each range and CGNAT.
  for (uint32_t ip :
       {hostIp(9, 255, 255, 255), hostIp(11, 0, 0, 0), hostIp(172, 15, 255, 255), hostIp(172, 32, 0, 0),
        hostIp(192, 167, 255, 255), hostIp(192, 169, 0, 0), hostIp(128, 0, 0, 1), hostIp(169, 253, 0, 1),
        hostIp(169, 255, 0, 1), hostIp(100, 64, 0, 1), hostIp(8, 8, 8, 8), hostIp(1, 1, 1, 1),
        hostIp(0, 0, 0, 0), hostIp(255, 255, 255, 255)})
    TEST_ASSERT_FALSE(util::isPrivateIpv4(ip));
}

static void test_certificate_dates_against_the_clock() {
  util::CertTime from{2026, 1, 1, 0, 0, 0}, to{2026, 12, 31, 23, 59, 59};
  util::CivilTime now;
  now.year = 2026;
  now.month = 11;
  now.day = 13;
  const int64_t mid = util::unixFromCivil(now, 0);
  TEST_ASSERT_EQUAL(static_cast<int>(util::CertValidity::kValid),
                    static_cast<int>(util::certValidity(from, to, mid)));
  const int64_t end = util::unixFromCivil(util::CivilTime{2026, 12, 31, 23, 59, 59}, 0);
  TEST_ASSERT_EQUAL(static_cast<int>(util::CertValidity::kValid),
                    static_cast<int>(util::certValidity(from, to, end + 3600)));  // within the slack
  TEST_ASSERT_EQUAL(static_cast<int>(util::CertValidity::kExpired),
                    static_cast<int>(util::certValidity(from, to, end + 3601)));
  const int64_t start = util::unixFromCivil(util::CivilTime{2026, 1, 1, 0, 0, 0}, 0);
  TEST_ASSERT_EQUAL(static_cast<int>(util::CertValidity::kNotYetValid),
                    static_cast<int>(util::certValidity(from, to, start - 3601)));
  TEST_ASSERT_EQUAL(static_cast<int>(util::CertValidity::kExpired),
                    static_cast<int>(util::certValidity(from, to, mid + 365LL * 86400, 0)));
}

// --- CA bundle filter (ESP-IDF x509 bundle format) ------------------------------------

static std::vector<uint8_t> derSubject(const std::string& cn) {
  // SEQUENCE { SET { SEQUENCE { OID 2.5.4.3, UTF8String cn } } } with DER lengths.
  auto tlv = [](uint8_t tag, const std::vector<uint8_t>& v) {
    std::vector<uint8_t> o{tag};
    if (v.size() < 0x80) {
      o.push_back(static_cast<uint8_t>(v.size()));
    } else {
      o.push_back(0x82);
      o.push_back(static_cast<uint8_t>(v.size() >> 8));
      o.push_back(static_cast<uint8_t>(v.size()));
    }
    o.insert(o.end(), v.begin(), v.end());
    return o;
  };
  std::vector<uint8_t> attr{0x06, 0x03, 0x55, 0x04, 0x03};
  const std::vector<uint8_t> value = tlv(0x0C, std::vector<uint8_t>(cn.begin(), cn.end()));
  attr.insert(attr.end(), value.begin(), value.end());
  return tlv(0x30, tlv(0x31, tlv(0x30, attr)));
}

// Builds a bundle from (common name, key bytes), sorted by DER subject like ESP-IDF's.
static std::vector<uint8_t> makeBundle(std::vector<std::pair<std::string, std::string>> certs) {
  std::vector<std::pair<std::vector<uint8_t>, std::string>> entries;
  for (auto& c : certs) entries.push_back({derSubject(c.first), c.second});
  std::sort(entries.begin(), entries.end());
  std::vector<uint8_t> out(entries.size() * 4);
  for (size_t i = 0; i < entries.size(); i++) {
    const uint32_t off = static_cast<uint32_t>(out.size());
    for (int b = 0; b < 4; b++) out[i * 4 + b] = static_cast<uint8_t>(off >> (8 * b));
    const auto& name = entries[i].first;
    const auto& key = entries[i].second;
    out.push_back(static_cast<uint8_t>(name.size()));
    out.push_back(static_cast<uint8_t>(name.size() >> 8));
    out.push_back(static_cast<uint8_t>(key.size()));
    out.push_back(static_cast<uint8_t>(key.size() >> 8));
    out.insert(out.end(), name.begin(), name.end());
    out.insert(out.end(), key.begin(), key.end());
  }
  return out;
}

static const char* const kDistrusted[] = {"emSign ECC Root CA - G3"};

static void test_ca_bundle_filter_removes_only_the_distrusted_root() {
  // GHSA-6q48-6c7w-9gw2: intermediates under emSign ECC Root CA - G3 were compromised;
  // the other emSign roots are unaffected and stay.
  const auto in = makeBundle({{"DigiCert Global Root G2", "KEY-DIGICERT"},
                              {"emSign ECC Root CA - G3", "KEY-EMSIGN-ECC-G3"},
                              {"emSign Root CA - G1", "KEY-EMSIGN-G1"},
                              {"emSign ECC Root CA - C3", "KEY-EMSIGN-ECC-C3"},
                              {"ISRG Root X1", "KEY-ISRG"}});
  TEST_ASSERT_TRUE(util::caBundleValid(in.data(), in.size(), 200));
  TEST_ASSERT_EQUAL(5, util::caBundleCount(in.data(), in.size()));
  std::vector<uint8_t> out(in.size());
  size_t removed = 99;
  const size_t n =
      util::filterCaBundle(in.data(), in.size(), kDistrusted, 1, out.data(), out.size(), &removed);
  TEST_ASSERT_TRUE(n > 0);
  TEST_ASSERT_EQUAL(1, removed);
  out.resize(n);
  TEST_ASSERT_TRUE(util::caBundleValid(out.data(), out.size(), 200));
  TEST_ASSERT_EQUAL(4, util::caBundleCount(out.data(), out.size()));
  const std::string text(out.begin(), out.end());
  TEST_ASSERT_TRUE(text.find("KEY-EMSIGN-ECC-G3") == std::string::npos);
  for (const char* kept : {"KEY-DIGICERT", "KEY-EMSIGN-G1", "KEY-EMSIGN-ECC-C3", "KEY-ISRG"})
    TEST_ASSERT_TRUE_MESSAGE(text.find(kept) != std::string::npos, kept);
  // Still sorted by subject (ESP-IDF binary-searches it): equal to a bundle built
  // without the root in the first place.
  const auto expect = makeBundle({{"DigiCert Global Root G2", "KEY-DIGICERT"},
                                  {"emSign Root CA - G1", "KEY-EMSIGN-G1"},
                                  {"emSign ECC Root CA - C3", "KEY-EMSIGN-ECC-C3"},
                                  {"ISRG Root X1", "KEY-ISRG"}});
  TEST_ASSERT_TRUE(out == expect);
}

static void test_ca_bundle_filter_matches_the_common_name_exactly() {
  const auto in =
      makeBundle({{"emSign ECC Root CA - G30", "K1"}, {"emSign ECC Root CA - G", "K2"}, {"x", "K3"}});
  std::vector<uint8_t> out(in.size());
  size_t removed = 9;
  const size_t n =
      util::filterCaBundle(in.data(), in.size(), kDistrusted, 1, out.data(), out.size(), &removed);
  TEST_ASSERT_EQUAL(in.size(), n);
  TEST_ASSERT_EQUAL(0, removed);
  out.resize(n);
  TEST_ASSERT_TRUE(out == in);  // nothing matched: an identical copy
}

static void test_ca_bundle_filter_refuses_malformed_input() {
  const auto good = makeBundle({{"A", "k"}, {"B", "k"}});
  std::vector<uint8_t> out(good.size() + 16);
  auto filter = [&](std::vector<uint8_t> b) {
    return util::filterCaBundle(b.data(), b.size(), kDistrusted, 1, out.data(), out.size(), nullptr);
  };
  TEST_ASSERT_EQUAL(0, filter({}));
  TEST_ASSERT_EQUAL(0, filter({0, 0, 0, 0}));                                        // zero count
  TEST_ASSERT_EQUAL(0, filter(std::vector<uint8_t>(good.begin(), good.end() - 1)));  // truncated
  auto bad = good;
  bad[0] = 6;  // first offset not a multiple of 4
  TEST_ASSERT_EQUAL(0, filter(bad));
  bad = good;
  bad[4] = static_cast<uint8_t>(bad[4] + 1);  // second offset doesn't follow the first entry
  TEST_ASSERT_EQUAL(0, filter(bad));
  auto trailing = good;
  trailing.push_back(0);  // bytes after the last entry
  TEST_ASSERT_EQUAL(0, filter(trailing));
  // Too small an output buffer, and a filter that would leave nothing.
  std::vector<uint8_t> tiny(good.size() - 1);
  TEST_ASSERT_EQUAL(
      0, util::filterCaBundle(good.data(), good.size(), kDistrusted, 1, tiny.data(), tiny.size(), nullptr));
  const auto only = makeBundle({{"emSign ECC Root CA - G3", "k"}});
  TEST_ASSERT_EQUAL(
      0, util::filterCaBundle(only.data(), only.size(), kDistrusted, 1, out.data(), out.size(), nullptr));
  TEST_ASSERT_FALSE(util::caBundleValid(good.data(), good.size(), 1));  // over the cert limit
}

static void test_firmware_distrusts_the_compromised_emsign_root() {
  // GHSA-6q48-6c7w-9gw2: only this emSign root; the exact name the bundle uses.
  TEST_ASSERT_EQUAL(1, util::kDistrustedRootCount);
  TEST_ASSERT_EQUAL_STRING("emSign ECC Root CA - G3", util::kDistrustedRoots[0]);
}

static void test_subject_common_name_with_a_long_form_length() {
  const std::string longName(200, 'n');
  const auto subj = derSubject(longName);
  const uint8_t* cn = nullptr;
  size_t len = 0;
  TEST_ASSERT_TRUE(util::subjectCommonName(subj.data(), subj.size(), &cn, &len));
  TEST_ASSERT_EQUAL(200, len);
  TEST_ASSERT_EQUAL_MEMORY(longName.data(), cn, 200);
  // A subject without a common name, and one cut off inside the value.
  const uint8_t noCn[] = {0x30, 0x0B, 0x31, 0x09, 0x30, 0x07, 0x06, 0x03, 0x55, 0x04, 0x0A, 0x0C, 0x00};
  TEST_ASSERT_FALSE(util::subjectCommonName(noCn, sizeof(noCn), &cn, &len));
  TEST_ASSERT_FALSE(util::subjectCommonName(subj.data(), subj.size() - 5, &cn, &len));
}

static void test_button_hold_fires_on_release_after_ten_seconds() {
  util::ButtonHold b;
  uint32_t t = 0xFFFFF000;  // wraps during the hold
  auto hold = [&](uint32_t ms, uint32_t step) {
    for (uint32_t k = 0; k <= ms; k += step, t += step) TEST_ASSERT_FALSE(b.tick(true, t));
  };
  TEST_ASSERT_FALSE(b.tick(false, t));
  hold(10000, 250);
  TEST_ASSERT_TRUE(b.tick(false, t));
  TEST_ASSERT_FALSE(b.tick(false, t + 250));  // once
  hold(8000, 250);                            // too short
  TEST_ASSERT_FALSE(b.tick(false, t));
  // A serial tool that holds the line low (DTR) isn't a person at the button.
  hold(60000, 250);
  TEST_ASSERT_FALSE(b.tick(false, t));
}

static void test_button_hold_in_progress() {
  // Nothing may restart the board while someone holds BOOT (it would start in flashing mode),
  // but a serial tool that holds the line must not stop it for good.
  util::ButtonHold b;
  TEST_ASSERT_FALSE(b.inProgress(0));
  b.tick(true, 1000);
  TEST_ASSERT_TRUE(b.inProgress(1000));
  TEST_ASSERT_TRUE(b.inProgress(1000 + util::ButtonHold::kMaxMs));
  TEST_ASSERT_FALSE(b.inProgress(1001 + util::ButtonHold::kMaxMs));
  b.tick(false, 5000);
  TEST_ASSERT_FALSE(b.inProgress(5000));
}

static void test_button_hold_ignores_samples_far_apart() {
  // The task was busy (a download) between two short presses.
  util::ButtonHold b;
  TEST_ASSERT_FALSE(b.tick(true, 1000));
  TEST_ASSERT_FALSE(b.tick(true, 13000));
  TEST_ASSERT_FALSE(b.tick(false, 13250));
  TEST_ASSERT_FALSE(b.tick(true, 20000));
  TEST_ASSERT_FALSE(b.tick(false, 32000));
  // A line that was low all along: how long is unknown, so it has to be let go first.
  b.tick(true, 40000);
  for (uint32_t t = 42000; t <= 55000; t += 250) TEST_ASSERT_FALSE(b.tick(true, t));
  TEST_ASSERT_FALSE(b.tick(false, 55250));
  for (uint32_t t = 56000; t <= 67000; t += 250) TEST_ASSERT_FALSE(b.tick(true, t));
  TEST_ASSERT_TRUE(b.tick(false, 67250));
}

static void test_button_short_press() {
  const auto press = [](util::ButtonHold& b, uint32_t t, uint32_t ms, uint32_t step) {
    for (uint32_t k = 0; k < ms; k += step) TEST_ASSERT_FALSE(b.tick(true, t + k));
    const bool reset = b.tick(false, t + ms);
    const bool shortPress = b.takeShortPress();
    TEST_ASSERT_FALSE(b.takeShortPress());  // once
    return reset ? 'R' : shortPress ? 'S' : '-';
  };
  util::ButtonHold b;
  TEST_ASSERT_EQUAL('-', press(b, 1000, 200, 10));  // low since before the first look
  TEST_ASSERT_EQUAL('S', press(b, 2000, 200, 10));
  TEST_ASSERT_EQUAL('S', press(b, 3000, 200, 100));  // while a page is sent
  TEST_ASSERT_EQUAL('S', press(b, 5000, 3000, 50));
  TEST_ASSERT_EQUAL('-', press(b, 10000, 3100, 50));
  TEST_ASSERT_EQUAL('-', press(b, 15000, 40, 2));     // a bounce
  TEST_ASSERT_EQUAL('-', press(b, 16000, 100, 100));  // one low sample: how long is unknown
  TEST_ASSERT_EQUAL('R', press(b, 20000, 10000, 50));
  TEST_ASSERT_EQUAL('-', press(b, 40000, 60000, 50));  // a serial tool
  // A press that nobody asked for doesn't wait to be used.
  b.tick(true, 110000);
  b.tick(true, 110100);
  b.tick(false, 110110);
  TEST_ASSERT_TRUE(b.takeShortPress());  // taken and thrown away
  TEST_ASSERT_FALSE(b.takeShortPress());
}

// ---- upload_limit.h

struct CountingLock final : hal::ILock {
  void lock() override { TEST_ASSERT_EQUAL(1, ++depth); }  // not recursive on the device
  void unlock() override { depth--; }
  int depth = 0;
};

struct Upload {
  FakeClock clock;
  CountingLock lock;
  util::UploadLimit limit{clock, lock, 300000};
  std::vector<int> cuts;
  void watch() {
    limit.watch([this](int fd) {
      TEST_ASSERT_EQUAL(1, lock.depth);  // the socket can't be closed meanwhile
      cuts.push_back(fd);
    });
  }
};

static void test_upload_limit_ends_a_trickle() {
  Upload u;
  u.watch();
  u.limit.start(7);
  u.clock.advanceMs(300000);
  u.watch();
  TEST_ASSERT_FALSE(u.limit.over());
  u.limit.start(7);  // a second file doesn't start it again
  u.clock.advanceMs(1);
  u.watch();  // while the owner still waits for the next byte
  u.watch();
  TEST_ASSERT_EQUAL(1, u.cuts.size());
  TEST_ASSERT_EQUAL(7, u.cuts[0]);
  TEST_ASSERT_TRUE(u.limit.over());
  u.limit.stop();
  TEST_ASSERT_FALSE(u.limit.over());
}

static void test_upload_limit_leaves_later_connections_alone() {
  Upload u;
  u.limit.start(7);
  u.clock.advanceMs(299999);
  u.limit.stop();  // arrived; the descriptor may soon belong to something else
  u.clock.advanceMs(1000000);
  u.watch();
  TEST_ASSERT_EQUAL(0, u.cuts.size());
  u.limit.start(8);  // with its own time
  u.clock.advanceMs(299999);
  u.watch();
  TEST_ASSERT_EQUAL(0, u.cuts.size());
}

static void test_upload_limit_does_not_count_our_own_work() {
  Upload u;
  u.limit.start(7);
  u.clock.advanceMs(299000);
  u.limit.pause();
  u.clock.advanceMs(60000);  // checking a large list
  u.watch();
  TEST_ASSERT_FALSE(u.limit.over());
  u.limit.resume();
  u.clock.advanceMs(1000);
  TEST_ASSERT_FALSE(u.limit.over());
  u.clock.advanceMs(1);
  TEST_ASSERT_TRUE(u.limit.over());
  // Without an upload nothing happens.
  u.limit.stop();
  u.limit.pause();
  u.limit.resume();
  u.clock.advanceMs(1000000);
  u.watch();
  TEST_ASSERT_EQUAL(0, u.cuts.size());
}

static void test_upload_limit_starts_every_upload_from_zero() {
  Upload u;
  u.limit.start(7);
  u.clock.advanceMs(299000);
  u.limit.pause();
  u.limit.stop();  // ended while paused, with nearly all of its time used
  u.limit.start(8);
  u.clock.advanceMs(300000);
  TEST_ASSERT_FALSE(u.limit.over());
  u.clock.advanceMs(1);
  TEST_ASSERT_TRUE(u.limit.over());
}

static void test_upload_limit_counts_every_stretch_once() {
  Upload u;
  u.limit.start(7);
  for (int i = 0; i < 3; i++) {
    u.clock.advanceMs(100000);
    u.limit.pause();
    u.clock.advanceMs(50000);
    u.limit.pause();  // again: changes nothing
    u.clock.advanceMs(50000);
    u.limit.resume();
    u.limit.resume();
  }
  TEST_ASSERT_FALSE(u.limit.over());
  u.clock.advanceMs(1);
  TEST_ASSERT_TRUE(u.limit.over());
}

static void test_upload_limit_survives_a_clock_wrap() {
  Upload u;
  u.clock.advanceMs(UINT64_MAX - u.clock.monotonicMs() - 1000);  // wraps in one second
  u.limit.start(7);
  u.clock.advanceMs(300000);
  TEST_ASSERT_TRUE(u.clock.monotonicMs() < 300000);  // it did wrap
  TEST_ASSERT_FALSE(u.limit.over());
  u.clock.advanceMs(1);
  TEST_ASSERT_TRUE(u.limit.over());
}

int main(int, char**) {
  UNITY_BEGIN();
  RUN_TEST(test_ca_bundle_filter_removes_only_the_distrusted_root);
  RUN_TEST(test_ca_bundle_filter_matches_the_common_name_exactly);
  RUN_TEST(test_ca_bundle_filter_refuses_malformed_input);
  RUN_TEST(test_subject_common_name_with_a_long_form_length);
  RUN_TEST(test_firmware_distrusts_the_compromised_emsign_root);
  RUN_TEST(test_certificate_dates_against_the_clock);
  RUN_TEST(test_send_with_deadline_sends_everything_in_pieces);
  RUN_TEST(test_send_with_deadline_gives_up_on_a_trickling_reader);
  RUN_TEST(test_send_with_deadline_stops_when_the_connection_goes);
  RUN_TEST(test_upload_limit_starts_every_upload_from_zero);
  RUN_TEST(test_upload_limit_counts_every_stretch_once);
  RUN_TEST(test_upload_limit_survives_a_clock_wrap);
  RUN_TEST(test_write_pacer_gives_the_cpus_half_the_time);
  RUN_TEST(test_write_pacer_ignores_fast_writes_but_adds_them_up);
  RUN_TEST(test_write_pacer_counts_time_waiting_for_the_network);
  RUN_TEST(test_write_pacer_does_not_save_up_waiting_time);
  RUN_TEST(test_write_pacer_caps_the_rest_after_one_very_slow_write);
  RUN_TEST(test_write_pacer_counts_oversleeping_and_always_returns);
  RUN_TEST(test_write_pacer_survives_a_clock_wrap);
  RUN_TEST(test_send_all_handles_partial_sends);
  RUN_TEST(test_send_all_gives_up_on_a_trickling_reader);
  RUN_TEST(test_send_all_stops_on_error_and_accepts_empty);
  RUN_TEST(test_private_ipv4_ranges);
  RUN_TEST(test_held_lock_is_released_on_every_way_out);
  RUN_TEST(test_held_lock_never_releases_somebody_elses_lock);
  RUN_TEST(test_crc32_matches_zlib_check_value);
  RUN_TEST(test_crc32_incremental_equals_one_shot);
  RUN_TEST(test_crc32_empty_is_zero);
  RUN_TEST(test_byte_helpers_round_trip);
  RUN_TEST(test_civil_epoch_and_utc_offset);
  RUN_TEST(test_civil_round_trip_including_leap_day);
  RUN_TEST(test_sha256_vectors);
  RUN_TEST(test_hmac_sha256_vectors);
  RUN_TEST(test_pbkdf2_sha256_vectors);
  RUN_TEST(test_constant_time_equal);
  RUN_TEST(test_pick_networks_dedupes_sorts_and_drops_hidden);
  RUN_TEST(test_pick_networks_keeps_strongest_within_cap);
  RUN_TEST(test_an_open_twin_does_not_hide_the_password);
  RUN_TEST(test_the_strictest_twin_counts);
  RUN_TEST(test_security_of_the_scanned_mode);
  RUN_TEST(test_names_on_the_console_have_no_control_bytes);
  RUN_TEST(test_signal_bars_thresholds);
  RUN_TEST(test_check_credentials);
  RUN_TEST(test_join_problem_claims_only_what_the_events_prove);
  RUN_TEST(test_join_problem_no_address);
  RUN_TEST(test_join_never_joined_opens_portal_at_once);
  RUN_TEST(test_join_known_network_never_opens_portal);
  RUN_TEST(test_join_retry_delay_backs_off_to_30s);
  RUN_TEST(test_wifi_supervisor_retries_with_backoff);
  RUN_TEST(test_wifi_supervisor_reports_recovery_and_resets);
  RUN_TEST(test_wifi_supervisor_reboots_after_10_min_across_millis_wrap);
  RUN_TEST(test_wifi_supervisor_counts_only_an_outage_without_a_break);
  RUN_TEST(test_wifi_supervisor_waits_for_dhcp_before_retrying);
  RUN_TEST(test_wifi_supervisor_dhcp_grace_restarts_with_each_association);
  RUN_TEST(test_wifi_supervisor_ip_loss_without_disassociation_gets_dhcp_grace);
  RUN_TEST(test_wifi_supervisor_dhcp_hold_never_blocks_the_reboot);
  RUN_TEST(test_button_hold_fires_on_release_after_ten_seconds);
  RUN_TEST(test_button_hold_in_progress);
  RUN_TEST(test_button_hold_ignores_samples_far_apart);
  RUN_TEST(test_button_short_press);
  RUN_TEST(test_upload_limit_ends_a_trickle);
  RUN_TEST(test_upload_limit_leaves_later_connections_alone);
  RUN_TEST(test_upload_limit_does_not_count_our_own_work);
  return UNITY_END();
}
