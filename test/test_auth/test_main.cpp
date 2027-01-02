// Tests for lib/core/auth: hashed password storage, forced change of the public
// placeholder password, login lockout with backoff, and Host/Origin checks.

#include <unity.h>

#include <cstring>
#include <string>

#include "auth/auth.h"
#include "auth/random_key.h"
#include "fakes/fake_clock.h"
#include "fakes/fake_random.h"
#include "fakes/mem_kv_store.h"

static MemKvStore kv;
static FakeRandom fakeRandom;
static FakeClock fakeClock;

void setUp() {
  kv = MemKvStore{};
  fakeRandom = FakeRandom{};
  fakeClock = FakeClock{};
}
void tearDown() {}

static void test_placeholder_password_never_authenticates() {
  // The placeholder is public (it's in secrets.example.h): anyone on the LAN could use
  // it to claim the device. Only the serial-console setup code may set the password.
  auth::PasswordStore s(kv, fakeRandom, "admin", auth::kPlaceholderPassword);
  TEST_ASSERT_TRUE(s.mustChange());
  TEST_ASSERT_EQUAL(12, strlen(s.setupCode()));
  TEST_ASSERT_FALSE(s.verify("admin", auth::kPlaceholderPassword));
  TEST_ASSERT_FALSE(s.verify("admin", ""));
  const char* why = nullptr;
  TEST_ASSERT_FALSE(s.change(auth::kPlaceholderPassword, "correct horse battery", &why));
  TEST_ASSERT_EQUAL_STRING("current password is wrong", why);
  const std::string code = s.setupCode();
  TEST_ASSERT_TRUE(s.verify("admin", code.c_str()));
  TEST_ASSERT_FALSE(s.change(code.c_str(), "short", &why));
  TEST_ASSERT_EQUAL_STRING("new password must be at least 10 characters", why);
  TEST_ASSERT_TRUE(s.change(code.c_str(), "correct horse battery", &why));
  TEST_ASSERT_FALSE(s.mustChange());
  TEST_ASSERT_EQUAL_STRING("", s.setupCode());
  TEST_ASSERT_FALSE(s.verify("admin", code.c_str()));  // the code is single-use
}

static void test_setup_page_sets_the_first_password_without_the_code() {
  auth::PasswordStore s(kv, fakeRandom, "admin", auth::kPlaceholderPassword);
  const std::string code = s.setupCode();
  const char* why = nullptr;
  TEST_ASSERT_TRUE(s.canSetInitial());
  TEST_ASSERT_FALSE(s.setInitial("short", &why));
  TEST_ASSERT_EQUAL_STRING("new password must be at least 10 characters", why);
  TEST_ASSERT_FALSE(s.setInitial(std::string(65, 'a').c_str(), &why));
  TEST_ASSERT_FALSE(s.setInitial(auth::kPlaceholderPassword, &why));
  TEST_ASSERT_FALSE(s.setInitial(nullptr, &why));
  TEST_ASSERT_TRUE(s.mustChange());  // nothing saved by the refused ones
  TEST_ASSERT_TRUE(s.setInitial("chosen on the phone", &why));
  TEST_ASSERT_FALSE(s.mustChange());
  TEST_ASSERT_TRUE(s.verify("admin", "chosen on the phone"));
  TEST_ASSERT_FALSE(s.verify("admin", code.c_str()));
}

static void test_first_password_can_be_retyped_until_wifi_joins() {
  {
    auth::PasswordStore(kv, fakeRandom, "admin", "").setInitial("first attempt", nullptr);
  }
  // The Wi-Fi password was wrong: the setup page opens again after a restart.
  auth::PasswordStore again(kv, fakeRandom, "admin", "");
  TEST_ASSERT_TRUE(again.canSetInitial());
  TEST_ASSERT_TRUE(again.setInitial("second attempt", nullptr));
  TEST_ASSERT_FALSE(again.verify("admin", "first attempt"));
  TEST_ASSERT_TRUE(again.lockInitial());  // joined
  const char* why = nullptr;
  TEST_ASSERT_FALSE(again.setInitial("a stranger's pick", &why));
  TEST_ASSERT_EQUAL_STRING("a dashboard password is already set", why);
  // "Forget Wi-Fi" opens the setup network again later: still locked.
  auth::PasswordStore later(kv, fakeRandom, "admin", "");
  TEST_ASSERT_FALSE(later.canSetInitial());
  TEST_ASSERT_FALSE(later.setInitial("a stranger's pick", nullptr));
  TEST_ASSERT_TRUE(later.verify("admin", "second attempt"));
}

static void test_setup_page_never_replaces_an_existing_password() {
  // Boards set up with older firmware (a stored password, no marker).
  auth::PasswordStore old(kv, fakeRandom, "admin", "");
  const std::string code = old.setupCode();
  TEST_ASSERT_TRUE(old.change(code.c_str(), "set with the serial code", nullptr));
  TEST_ASSERT_FALSE(old.canSetInitial());
  TEST_ASSERT_FALSE(auth::PasswordStore(kv, fakeRandom, "admin", "").canSetInitial());
  // A real secrets.h password counts as set too.
  kv = MemKvStore{};
  auth::PasswordStore fromSecrets(kv, fakeRandom, "admin", "initial-secret-123");
  TEST_ASSERT_FALSE(fromSecrets.canSetInitial());
  TEST_ASSERT_FALSE(fromSecrets.setInitial("a stranger's pick", nullptr));
}

static void test_changing_the_password_ends_the_setup_window() {
  auth::PasswordStore s(kv, fakeRandom, "admin", "");
  TEST_ASSERT_TRUE(s.setInitial("chosen on the phone", nullptr));
  TEST_ASSERT_TRUE(s.change("chosen on the phone", "changed afterwards", nullptr));
  TEST_ASSERT_FALSE(s.canSetInitial());
  TEST_ASSERT_FALSE(auth::PasswordStore(kv, fakeRandom, "admin", "").canSetInitial());
}

static void test_stale_setup_marker_never_reopens_the_setup_page() {
  // A power cut after the marker, before the password: only the marker is stored.
  kv.setU32(auth::PasswordStore::kInitialKey, 1);
  auth::PasswordStore s(kv, fakeRandom, "admin", "");
  const std::string code = s.setupCode();
  TEST_ASSERT_TRUE(s.change(code.c_str(), "set with the serial code", nullptr));
  TEST_ASSERT_FALSE(auth::PasswordStore(kv, fakeRandom, "admin", "").canSetInitial());
  // Joining Wi-Fi clears it even with no password set yet.
  kv = MemKvStore{};
  kv.setU32(auth::PasswordStore::kInitialKey, 1);
  TEST_ASSERT_TRUE(auth::PasswordStore(kv, fakeRandom, "admin", "").lockInitial());
  uint32_t marker = 1;
  TEST_ASSERT_TRUE(kv.getU32(auth::PasswordStore::kInitialKey, marker));
  TEST_ASSERT_EQUAL_UINT32(0, marker);
}

static void test_write_order_survives_a_power_cut() {
  {  // Setup page, cut after the first write: only the marker is there, still unclaimed.
    kv.failAfter = 1;
    auth::PasswordStore s(kv, fakeRandom, "admin", "");
    TEST_ASSERT_FALSE(s.setInitial("chosen on the phone", nullptr));
    TEST_ASSERT_TRUE(s.mustChange());
    kv.failAfter = SIZE_MAX;
    auth::PasswordStore rebooted(kv, fakeRandom, "admin", "");
    TEST_ASSERT_FALSE(rebooted.hasStoredPassword());
    TEST_ASSERT_TRUE(rebooted.setInitial("chosen on the phone", nullptr));
  }
  // Password change, marker can't be cleared: the change is refused, not left replaceable.
  auth::PasswordStore s(kv, fakeRandom, "admin", "");
  kv.failWrites = true;
  TEST_ASSERT_FALSE(s.change("chosen on the phone", "changed afterwards", nullptr));
  kv.failWrites = false;
  kv.failAfter = kv.writes + 1;  // marker cleared, then the cut: the old one, now final
  TEST_ASSERT_FALSE(s.change("chosen on the phone", "changed afterwards", nullptr));
  auth::PasswordStore after(kv, fakeRandom, "admin", "");
  TEST_ASSERT_TRUE(after.verify("admin", "chosen on the phone"));
  TEST_ASSERT_FALSE(after.canSetInitial());
}

static void test_failed_save_keeps_the_board_unclaimed() {
  auth::PasswordStore s(kv, fakeRandom, "admin", "");
  kv.failWrites = true;
  const char* why = nullptr;
  TEST_ASSERT_FALSE(s.setInitial("chosen on the phone", &why));
  TEST_ASSERT_EQUAL_STRING("could not save (NVS error)", why);
  TEST_ASSERT_TRUE(s.mustChange());
  TEST_ASSERT_TRUE(s.verify("admin", s.setupCode()));
}

static void test_missing_or_weak_default_also_needs_setup_code() {
  auth::PasswordStore none(kv, fakeRandom, "admin", "");
  TEST_ASSERT_TRUE(none.mustChange());
  TEST_ASSERT_FALSE(none.verify("admin", ""));
  auth::PasswordStore weak(kv, fakeRandom, "admin", "admin123");
  TEST_ASSERT_TRUE(weak.mustChange());
  TEST_ASSERT_FALSE(weak.verify("admin", "admin123"));
  auth::PasswordStore null(kv, fakeRandom, nullptr, nullptr);
  TEST_ASSERT_TRUE(null.mustChange());
  TEST_ASSERT_EQUAL_STRING("admin", null.user());
}

static void test_changed_password_is_hashed_and_survives_reboot() {
  {
    auth::PasswordStore s(kv, fakeRandom, "admin", "initial-secret-123");
    TEST_ASSERT_FALSE(s.mustChange());  // a real secrets.h password is accepted as-is
    TEST_ASSERT_TRUE(s.change("initial-secret-123", "a much better passphrase", nullptr));
  }
  uint8_t rec[64];
  size_t len = 0;
  TEST_ASSERT_TRUE(kv.getBlob(auth::PasswordStore::kKey, rec, sizeof(rec), len));
  TEST_ASSERT_EQUAL(52, len);
  const std::string stored(reinterpret_cast<char*>(rec), len);
  TEST_ASSERT_TRUE(stored.find("better") == std::string::npos);  // never stored in clear

  auth::PasswordStore rebooted(kv, fakeRandom, "admin", "initial-secret-123");
  TEST_ASSERT_TRUE(rebooted.hasStoredPassword());
  TEST_ASSERT_TRUE(rebooted.verify("admin", "a much better passphrase"));
  TEST_ASSERT_FALSE(rebooted.verify("admin", "initial-secret-123"));  // secrets.h no longer works
  TEST_ASSERT_FALSE(rebooted.verify("root", "a much better passphrase"));
}

static void test_old_password_stops_working_after_change_even_if_cached() {
  auth::PasswordStore s(kv, fakeRandom, "admin", "initial-secret-123");
  TEST_ASSERT_TRUE(s.verify("admin", "initial-secret-123"));  // now cached
  TEST_ASSERT_TRUE(s.change("initial-secret-123", "another-strong-one", nullptr));
  TEST_ASSERT_FALSE(s.verify("admin", "initial-secret-123"));
  TEST_ASSERT_TRUE(s.verify("admin", "another-strong-one"));
  const char* why = nullptr;
  TEST_ASSERT_FALSE(s.change("wrong-current-pass", "yet-another-password", &why));
  TEST_ASSERT_EQUAL_STRING("current password is wrong", why);
}

static void test_salts_differ_between_changes() {
  auth::PasswordStore s(kv, fakeRandom, "admin", "initial-secret-123");
  s.change("initial-secret-123", "same-new-password", nullptr);
  uint8_t a[64], b[64];
  size_t la, lb;
  kv.getBlob(auth::PasswordStore::kKey, a, sizeof(a), la);
  s.change("same-new-password", "other-new-password", nullptr);
  s.change("other-new-password", "same-new-password", nullptr);
  kv.getBlob(auth::PasswordStore::kKey, b, sizeof(b), lb);
  TEST_ASSERT_FALSE(memcmp(a, b, 16) == 0);  // same password, new salt -> new record
}

static void test_login_guard_locks_out_with_backoff() {
  auth::LoginGuard g(fakeClock);
  const uint32_t ip = 0x0A000005;
  for (int i = 0; i < 4; i++) {
    TEST_ASSERT_TRUE(g.allowed(ip));
    g.onFailure(ip);
  }
  TEST_ASSERT_TRUE(g.allowed(ip));
  g.onFailure(ip);  // 5th failure: locked for 30 s
  TEST_ASSERT_FALSE(g.allowed(ip));
  TEST_ASSERT_EQUAL_UINT32(30, g.retryAfterSeconds(ip));
  TEST_ASSERT_TRUE(g.allowed(0x0A000006));  // other clients unaffected
  fakeClock.advanceSeconds(30);
  TEST_ASSERT_TRUE(g.allowed(ip));
  g.onFailure(ip);  // next failure doubles the lock
  TEST_ASSERT_EQUAL_UINT32(60, g.retryAfterSeconds(ip));
  for (int i = 0; i < 10; i++) {
    fakeClock.advanceSeconds(400);
    g.onFailure(ip);
  }
  TEST_ASSERT_EQUAL_UINT32(300, g.retryAfterSeconds(ip));  // capped at 5 min
  fakeClock.advanceSeconds(300);
  g.onSuccess(ip);
  TEST_ASSERT_TRUE(g.allowed(ip));
  g.onFailure(ip);
  TEST_ASSERT_TRUE(g.allowed(ip));  // counter reset by the success
}

static void test_locked_clients_cannot_be_evicted_by_others() {
  auth::LoginGuard g(fakeClock);
  const uint32_t attacker = 0x0A000063;
  for (int i = 0; i < 5; i++) g.onFailure(attacker);  // locked 30 s
  // 40 other addresses fail once each: more than the table holds, so entries are
  // evicted - but never the locked attacker.
  for (uint32_t k = 1; k <= 40; k++) g.onFailure(0x0A000100 + k);
  TEST_ASSERT_FALSE(g.allowed(attacker));
  TEST_ASSERT_TRUE(g.retryAfterSeconds(attacker) > 0);
}

static void test_one_client_cannot_lock_out_another() {
  auth::LoginGuard g(fakeClock);
  const uint32_t owner = 0x0A000002;
  for (int i = 0; i < 200; i++) g.onFailure(0x0A000063);  // attacker hammers from its address
  TEST_ASSERT_TRUE(g.allowed(owner));
  // An attacker controlling 33+ addresses can fill the table with locks; newcomers
  // then share one overflow entry, which the attacker can lock too (residual risk,
  // documented in ARCHITECTURE.md §9). A success never unlocks that shared entry.
  for (uint32_t k = 0; k < 40; k++)
    for (int i = 0; i < 5; i++) g.onFailure(0x0A000200 + k);
  TEST_ASSERT_FALSE(g.allowed(0x0A000300));  // newcomer: overflow entry is locked
  g.onSuccess(0x0A000300);
  TEST_ASSERT_FALSE(g.allowed(0x0A000300));
}

static void test_host_header_checks_block_dns_rebinding() {
  TEST_ASSERT_TRUE(auth::hostAllowed("192.168.1.50", "192.168.1.50", "s3adblock"));
  TEST_ASSERT_TRUE(auth::hostAllowed("192.168.1.50:80", "192.168.1.50", "s3adblock"));
  TEST_ASSERT_TRUE(auth::hostAllowed("S3AdBlock.local", "192.168.1.50", "s3adblock"));
  TEST_ASSERT_TRUE(auth::hostAllowed("s3adblock", "192.168.1.50", "s3adblock"));
  TEST_ASSERT_TRUE(auth::hostAllowed("adblock-02.local", "192.168.1.50", "adblock-02"));
  TEST_ASSERT_FALSE(auth::hostAllowed("s3adblock.local", "192.168.1.50", "adblock-02"));
  TEST_ASSERT_FALSE(auth::hostAllowed("adblock-02.local.evil.example", "192.168.1.50", "adblock-02"));
  TEST_ASSERT_FALSE(auth::hostAllowed("evil.example", "192.168.1.50", "s3adblock"));
  TEST_ASSERT_FALSE(auth::hostAllowed("s3adblock.local.evil.example", "192.168.1.50", "s3adblock"));
  TEST_ASSERT_FALSE(auth::hostAllowed("192.168.1.500", "192.168.1.50", "s3adblock"));
  TEST_ASSERT_FALSE(auth::hostAllowed("192.168.1.50:evil.example", "192.168.1.50", "s3adblock"));
  TEST_ASSERT_FALSE(auth::hostAllowed("192.168.1.50:", "192.168.1.50", "s3adblock"));
  TEST_ASSERT_FALSE(auth::hostAllowed("192.168.1.50:80:80", "192.168.1.50", "s3adblock"));
  TEST_ASSERT_FALSE(auth::hostAllowed("[::1]:80", "192.168.1.50", "s3adblock"));
  TEST_ASSERT_FALSE(auth::hostAllowed("", "192.168.1.50", "s3adblock"));
  TEST_ASSERT_FALSE(auth::hostAllowed(nullptr, "192.168.1.50", "s3adblock"));
}

static void test_origin_checks_block_cross_site_requests() {
  const char* ip = "192.168.1.50";
  TEST_ASSERT_TRUE(auth::originAllowed("http://192.168.1.50", nullptr, ip, "s3adblock"));
  TEST_ASSERT_TRUE(auth::originAllowed(nullptr, "http://s3adblock.local/settings", ip, "s3adblock"));
  TEST_ASSERT_TRUE(auth::originAllowed(nullptr, nullptr, ip, "s3adblock"));  // curl etc.
  TEST_ASSERT_TRUE(auth::originAllowed("http://adblock-02.local", nullptr, ip, "adblock-02"));
  TEST_ASSERT_FALSE(auth::originAllowed("http://s3adblock.local", nullptr, ip, "adblock-02"));
  TEST_ASSERT_FALSE(auth::originAllowed("https://evil.example", nullptr, ip, "s3adblock"));
  TEST_ASSERT_FALSE(auth::originAllowed("null", nullptr, ip, "s3adblock"));
  TEST_ASSERT_FALSE(auth::originAllowed("http://s3adblock.local@evil.example", nullptr, ip, "s3adblock"));
  TEST_ASSERT_FALSE(
      auth::originAllowed(nullptr, "http://evil.example/?x=http://192.168.1.50", ip, "s3adblock"));
  // Origin wins over Referer when both are present.
  TEST_ASSERT_FALSE(auth::originAllowed("http://evil.example", "http://192.168.1.50/", ip, "s3adblock"));
}

static void test_url_origin_for_the_dashboard_csp() {
  char o[64];
  TEST_ASSERT_TRUE(auth::urlOrigin("https://denzilrdz.github.io/esp32-s3-adblock/", o, sizeof(o)));
  TEST_ASSERT_EQUAL_STRING("https://denzilrdz.github.io", o);
  TEST_ASSERT_TRUE(auth::urlOrigin("http://192.168.0.101:8765/x/update.json", o, sizeof(o)));
  TEST_ASSERT_EQUAL_STRING("http://192.168.0.101:8765", o);
  TEST_ASSERT_TRUE(auth::urlOrigin("HTTPS://Example.ORG", o, sizeof(o)));  // no path, mixed case
  TEST_ASSERT_EQUAL_STRING("https://example.org", o);
  // The result goes into a Content-Security-Policy header: anything that is not a
  // plain http(s)://host[:port] must be refused, never passed through.
  const char* bad[] = {"",
                       "ftp://example.org/",
                       "//example.org/",
                       "https://",
                       "https:///path",
                       "https://exa mple.org/",
                       "https://example.org;script-src *",
                       "https://example.org'/",
                       "https://user@example.org/",
                       "https://example.org:/",
                       "https://example.org:99999/",
                       "javascript:alert(1)"};
  for (const char* u : bad) TEST_ASSERT_FALSE_MESSAGE(auth::urlOrigin(u, o, sizeof(o)), u);
  char tiny[12];
  TEST_ASSERT_FALSE(auth::urlOrigin("https://denzilrdz.github.io/", tiny, sizeof(tiny)));  // too long
  TEST_ASSERT_FALSE(auth::urlOrigin(nullptr, o, sizeof(o)));
}

static void test_sessions_start_validate_and_revoke() {
  auth::SessionStore s(fakeClock, fakeRandom);
  char a[auth::SessionStore::kTokenLength + 1], b[auth::SessionStore::kTokenLength + 1];
  s.create(a);
  s.create(b);
  TEST_ASSERT_EQUAL(auth::SessionStore::kTokenLength, strlen(a));
  for (const char* p = a; *p; p++) TEST_ASSERT_TRUE((*p >= '0' && *p <= '9') || (*p >= 'a' && *p <= 'f'));
  TEST_ASSERT_FALSE(strcmp(a, b) == 0);
  TEST_ASSERT_TRUE(s.valid(a));
  TEST_ASSERT_TRUE(s.valid(b));
  std::string wrong(a);
  wrong[0] = wrong[0] == '0' ? '1' : '0';
  TEST_ASSERT_FALSE(s.valid(wrong.c_str()));
  TEST_ASSERT_FALSE(s.valid(std::string(a).substr(0, 31).c_str()));  // prefix is not enough
  TEST_ASSERT_FALSE(s.valid(""));
  TEST_ASSERT_FALSE(s.valid(nullptr));
  s.revoke(a);
  TEST_ASSERT_FALSE(s.valid(a));
  TEST_ASSERT_TRUE(s.valid(b));
  s.revokeAll();  // password change
  TEST_ASSERT_FALSE(s.valid(b));
}

static void test_sessions_expire_when_idle_and_after_max_age() {
  auth::SessionStore s(fakeClock, fakeRandom);
  char t[auth::SessionStore::kTokenLength + 1];
  s.create(t);
  fakeClock.advanceMs(auth::SessionStore::kIdleMs - 1);
  TEST_ASSERT_TRUE(s.valid(t));  // activity resets the idle timer
  fakeClock.advanceMs(auth::SessionStore::kIdleMs - 1);
  TEST_ASSERT_TRUE(s.valid(t));
  fakeClock.advanceMs(auth::SessionStore::kIdleMs);
  TEST_ASSERT_FALSE(s.valid(t));

  s.create(t);
  for (uint64_t ms = 0; ms < auth::SessionStore::kMaxAgeMs; ms += 60000) {
    TEST_ASSERT_TRUE(s.valid(t));  // a tab polling all day...
    fakeClock.advanceMs(60000);
  }
  TEST_ASSERT_FALSE(s.valid(t));  // ...still has to log in again after 24 h
}

static void test_new_login_replaces_least_recently_used_session() {
  auth::SessionStore s(fakeClock, fakeRandom);
  char t[auth::SessionStore::kSlots + 1][auth::SessionStore::kTokenLength + 1];
  for (size_t i = 0; i < auth::SessionStore::kSlots; i++) {
    s.create(t[i]);
    fakeClock.advanceMs(1000);
  }
  TEST_ASSERT_TRUE(s.valid(t[0]));  // t[1] is now the least recently used
  s.create(t[auth::SessionStore::kSlots]);
  TEST_ASSERT_FALSE(s.valid(t[1]));
  TEST_ASSERT_TRUE(s.valid(t[0]));
  for (size_t i = 2; i <= auth::SessionStore::kSlots; i++) TEST_ASSERT_TRUE(s.valid(t[i]));
}

static void test_cookie_value_parsing() {
  char v[40];
  TEST_ASSERT_TRUE(auth::cookieValue("ab_session=abc123", "ab_session", v, sizeof(v)));
  TEST_ASSERT_EQUAL_STRING("abc123", v);
  TEST_ASSERT_TRUE(auth::cookieValue("theme=dark; ab_session=xyz; other=1", "ab_session", v, sizeof(v)));
  TEST_ASSERT_EQUAL_STRING("xyz", v);
  TEST_ASSERT_TRUE(auth::cookieValue("x_ab_session=evil;ab_session=good", "ab_session", v, sizeof(v)));
  TEST_ASSERT_EQUAL_STRING("good", v);
  TEST_ASSERT_FALSE(auth::cookieValue("ab_sessionx=1", "ab_session", v, sizeof(v)));
  TEST_ASSERT_FALSE(auth::cookieValue("ab_session=", "ab_session", v, sizeof(v)));
  TEST_ASSERT_FALSE(auth::cookieValue("ab_session", "ab_session", v, sizeof(v)));
  TEST_ASSERT_FALSE(auth::cookieValue("", "ab_session", v, sizeof(v)));
  TEST_ASSERT_FALSE(auth::cookieValue(nullptr, "ab_session", v, sizeof(v)));
  char tiny[4];
  TEST_ASSERT_FALSE(auth::cookieValue("ab_session=toolong", "ab_session", tiny, sizeof(tiny)));
}

using Key = char[auth::ReadKey::kLength + 1];

static void test_read_key_is_random_and_stored_only_as_a_hash() {
  auth::ReadKey k(kv, fakeClock);
  TEST_ASSERT_FALSE(k.exists());
  for (const char* none : {"", "ab_", "ab_0000000000000000000000000000000000000000"})
    TEST_ASSERT_FALSE(k.verify(none));
  TEST_ASSERT_FALSE(k.verify(nullptr));
  for (uint32_t v : {0x01234567u, 0x89abcdefu, 0u, 0xffffffffu, 0xau}) fakeRandom.push(v);
  Key key;
  TEST_ASSERT_TRUE(k.make(fakeRandom, key));
  TEST_ASSERT_EQUAL_STRING("ab_0123456789abcdef00000000ffffffff0000000a", key);  // all 160 bits
  uint8_t raw[64];
  size_t len = 0;
  TEST_ASSERT_TRUE(kv.getBlob(auth::ReadKey::kStoreKey, raw, sizeof(raw), len));
  TEST_ASSERT_EQUAL_size_t(util::kSha256Size, len);
  TEST_ASSERT_TRUE(std::string(reinterpret_cast<char*>(raw), len).find("0123") == std::string::npos);
  TEST_ASSERT_TRUE(k.verify(key));
  TEST_ASSERT_TRUE(auth::ReadKey(kv, fakeClock).verify(key));  // after a restart
}

static void test_read_key_wrong_ones_are_refused() {
  auth::ReadKey k(kv, fakeClock);
  Key key;
  TEST_ASSERT_TRUE(k.make(fakeRandom, key));
  const std::string right = key;
  for (size_t i = 0; i < right.size(); i++) {
    std::string wrong = right;
    wrong[i] = wrong[i] == '1' ? '2' : '1';
    TEST_ASSERT_FALSE(k.verify(wrong.c_str()));
  }
  TEST_ASSERT_FALSE(k.verify(right.substr(1).c_str()));
  TEST_ASSERT_FALSE(k.verify((right + "0").c_str()));
  TEST_ASSERT_FALSE(k.verify((right + " ").c_str()));
  TEST_ASSERT_TRUE(k.verify(right.c_str()));
}

static void test_read_key_replace_and_remove() {
  auth::ReadKey k(kv, fakeClock);
  Key a, b;
  TEST_ASSERT_TRUE(k.make(fakeRandom, a));
  TEST_ASSERT_TRUE(k.make(fakeRandom, b));
  TEST_ASSERT_FALSE(k.verify(a));
  TEST_ASSERT_TRUE(k.verify(b));
  kv.failWrites = true;
  Key c = "untouched";
  TEST_ASSERT_FALSE(k.make(fakeRandom, c));  // not saved: the one before stays, and none is shown
  TEST_ASSERT_EQUAL_STRING("untouched", c);
  TEST_ASSERT_FALSE(k.remove());
  TEST_ASSERT_TRUE(k.verify(b));
  kv.failWrites = false;
  TEST_ASSERT_TRUE(k.remove());
  TEST_ASSERT_FALSE(k.exists());
  TEST_ASSERT_FALSE(k.verify(b));
  TEST_ASSERT_FALSE(auth::ReadKey(kv, fakeClock).exists());
  TEST_ASSERT_TRUE(k.remove());
  // Overwritten, but then the erase fails: what is left is no key, also after a restart.
  TEST_ASSERT_TRUE(k.make(fakeRandom, a));
  kv.failAfter = kv.writes + 1;
  TEST_ASSERT_TRUE(k.remove());
  TEST_ASSERT_EQUAL_size_t(1, kv.size());
  TEST_ASSERT_FALSE(auth::ReadKey(kv, fakeClock).exists());
  TEST_ASSERT_FALSE(auth::ReadKey(kv, fakeClock).verify(a));
}

static void test_read_key_says_when_it_was_used() {
  auth::ReadKey k(kv, fakeClock);
  Key key;
  TEST_ASSERT_TRUE(k.make(fakeRandom, key));
  TEST_ASSERT_EQUAL_INT32(-1, k.usedSecondsAgo());
  TEST_ASSERT_FALSE(k.verify("wrong"));
  TEST_ASSERT_EQUAL_INT32(-1, k.usedSecondsAgo());
  TEST_ASSERT_TRUE(k.verify(key));
  fakeClock.advanceMs(61500);
  TEST_ASSERT_EQUAL_INT32(61, k.usedSecondsAgo());
  TEST_ASSERT_TRUE(k.make(fakeRandom, key));
  TEST_ASSERT_EQUAL_INT32(-1, k.usedSecondsAgo());
}

// A password change keeps the key: Home Assistant goes on.
static void test_read_key_survives_a_password_change_and_is_no_password() {
  auth::PasswordStore s(kv, fakeRandom, "admin", "initial-secret-123");
  auth::ReadKey k(kv, fakeClock);
  Key key;
  TEST_ASSERT_TRUE(k.make(fakeRandom, key));
  TEST_ASSERT_TRUE(s.change("initial-secret-123", "another good one", nullptr));
  TEST_ASSERT_TRUE(auth::ReadKey(kv, fakeClock).verify(key));
  TEST_ASSERT_FALSE(s.verify("admin", key));
  TEST_ASSERT_FALSE(k.verify("another good one"));
}

// The same protections as the read-only key: both are auth::RandomKey.
static void test_pause_key_is_random_hashed_and_removable() {
  auth::PauseKey k(kv, fakeClock);
  TEST_ASSERT_FALSE(k.exists());
  TEST_ASSERT_FALSE(k.verify("ap_0000000000000000000000000000000000000000"));
  for (uint32_t v : {0x01234567u, 0x89abcdefu, 0u, 0xffffffffu, 0xau}) fakeRandom.push(v);
  Key key;
  TEST_ASSERT_TRUE(k.make(fakeRandom, key));
  TEST_ASSERT_EQUAL_STRING("ap_0123456789abcdef00000000ffffffff0000000a", key);
  uint8_t raw[64];
  size_t len = 0;
  TEST_ASSERT_TRUE(kv.getBlob(auth::PauseKey::kStoreKey, raw, sizeof(raw), len));
  TEST_ASSERT_EQUAL_size_t(util::kSha256Size, len);
  TEST_ASSERT_TRUE(std::string(reinterpret_cast<char*>(raw), len).find("0123") == std::string::npos);
  TEST_ASSERT_TRUE(auth::PauseKey(kv, fakeClock).verify(key));  // after a restart
  std::string wrong = key;
  wrong.back() = 'b';
  TEST_ASSERT_FALSE(k.verify(wrong.c_str()));
  kv.failWrites = true;
  TEST_ASSERT_FALSE(k.remove());
  TEST_ASSERT_TRUE(k.verify(key));
  kv.failWrites = false;
  TEST_ASSERT_TRUE(k.remove());
  TEST_ASSERT_FALSE(k.verify(key));
  TEST_ASSERT_FALSE(auth::PauseKey(kv, fakeClock).exists());
}

// Each key opens only its own routes, and making or removing one leaves the other alone.
static void test_the_two_keys_never_stand_in_for_each_other() {
  auth::PasswordStore s(kv, fakeRandom, "admin", "initial-secret-123");
  auth::ReadKey read(kv, fakeClock);
  auth::PauseKey pause(kv, fakeClock);
  Key r, p;
  TEST_ASSERT_TRUE(read.make(fakeRandom, r));
  TEST_ASSERT_FALSE(auth::PauseKey(kv, fakeClock).exists());
  TEST_ASSERT_TRUE(pause.make(fakeRandom, p));
  TEST_ASSERT_FALSE(read.verify(p));
  TEST_ASSERT_FALSE(pause.verify(r));
  // Nor with the other one's prefix.
  TEST_ASSERT_FALSE(pause.verify(("ap_" + std::string(r + 3)).c_str()));
  TEST_ASSERT_FALSE(read.verify(("ab_" + std::string(p + 3)).c_str()));
  TEST_ASSERT_EQUAL_INT32(-1, read.usedSecondsAgo());
  TEST_ASSERT_FALSE(s.verify("admin", p));
  TEST_ASSERT_FALSE(pause.verify("initial-secret-123"));
  TEST_ASSERT_TRUE(read.remove());
  TEST_ASSERT_TRUE(auth::PauseKey(kv, fakeClock).verify(p));
  TEST_ASSERT_TRUE(read.make(fakeRandom, r));
  TEST_ASSERT_TRUE(pause.remove());
  TEST_ASSERT_TRUE(auth::ReadKey(kv, fakeClock).verify(r));
}

// What a request with "Authorization: Bearer <value>" gets, for both kinds of key.
template <typename Own, typename Other>
static void checkRequests() {
  constexpr uint32_t kClient = 0x0a01a8c0, kNeighbour = 0x0b01a8c0;
  uint32_t retry = 99;
  Own own(kv, fakeClock);
  Other other(kv, fakeClock);
  // No key stored: nothing opens, not even nothing.
  for (const char* none :
       {static_cast<const char*>(nullptr), "", "x", "ab_0000000000000000000000000000000000000000"})
    TEST_ASSERT_TRUE(own.check(none, kNeighbour, retry) == auth::KeyCheck::kWrong);
  TEST_ASSERT_EQUAL_UINT32(0, retry);
  Key right, theirs;
  TEST_ASSERT_TRUE(other.make(fakeRandom, theirs));
  TEST_ASSERT_TRUE(own.check(theirs, kClient, retry) == auth::KeyCheck::kWrong);  // only the other one exists
  TEST_ASSERT_TRUE(own.make(fakeRandom, right));
  TEST_ASSERT_TRUE(own.check(right, kClient, retry) == auth::KeyCheck::kOpen);
  // Each wrong one counts: the fifth locks the address out.
  std::string wrong = right;
  wrong.back() = wrong.back() == '1' ? '2' : '1';
  for (const char* bad : {"", "x", static_cast<const char*>(theirs), wrong.c_str(), wrong.c_str()})
    TEST_ASSERT_TRUE(own.check(bad, kClient, retry) == auth::KeyCheck::kWrong);
  TEST_ASSERT_TRUE(own.check(wrong.c_str(), kClient, retry) == auth::KeyCheck::kLocked);
  TEST_ASSERT_EQUAL_UINT32(30, retry);
  // Only there, and only for this key. A right other key doesn't give new tries for this one.
  TEST_ASSERT_TRUE(own.check(wrong.c_str(), kNeighbour, retry) != auth::KeyCheck::kOpen);
  TEST_ASSERT_TRUE(other.check(theirs, kClient, retry) == auth::KeyCheck::kOpen);
  TEST_ASSERT_TRUE(other.check("x", kClient, retry) == auth::KeyCheck::kWrong);
  TEST_ASSERT_TRUE(own.check(wrong.c_str(), kClient, retry) == auth::KeyCheck::kLocked);
  // The right one opens during the lockout, and ends it.
  TEST_ASSERT_TRUE(own.check(right, kClient, retry) == auth::KeyCheck::kOpen);
  TEST_ASSERT_EQUAL_UINT32(0, retry);
  TEST_ASSERT_TRUE(own.check(wrong.c_str(), kClient, retry) == auth::KeyCheck::kWrong);
  TEST_ASSERT_TRUE(own.remove());
  TEST_ASSERT_TRUE(own.check(right, kClient, retry) == auth::KeyCheck::kWrong);
}

static void test_what_opens_a_route_of_the_read_only_key() {
  checkRequests<auth::ReadKey, auth::PauseKey>();
}

static void test_what_opens_a_route_of_the_pause_key() {
  checkRequests<auth::PauseKey, auth::ReadKey>();
}

// The names in NVS, written out: another one would lose the keys of boards in use with an update,
// and the reset with BOOT would leave the old hash behind.
static void test_keys_stored_by_other_versions_are_found() {
  const char read[] = "ab_0123456789abcdef0123456789abcdef01234567",
             pause[] = "ap_0123456789abcdef0123456789abcdef01234567";
  uint8_t h[util::kSha256Size];
  util::sha256(reinterpret_cast<const uint8_t*>(read), strlen(read), h);
  TEST_ASSERT_TRUE(kv.setBlob("read_key", h, sizeof(h)));
  TEST_ASSERT_TRUE(auth::ReadKey(kv, fakeClock).verify(read));
  TEST_ASSERT_FALSE(auth::PauseKey(kv, fakeClock).exists());
  util::sha256(reinterpret_cast<const uint8_t*>(pause), strlen(pause), h);
  TEST_ASSERT_TRUE(kv.setBlob("pause_key", h, sizeof(h)));
  TEST_ASSERT_TRUE(auth::PauseKey(kv, fakeClock).verify(pause));
  TEST_ASSERT_TRUE(auth::ReadKey::eraseStored(kv));
  TEST_ASSERT_TRUE(auth::PauseKey::eraseStored(kv));
  size_t len = 0;
  TEST_ASSERT_FALSE(kv.getBlob("read_key", h, sizeof(h), len));
  TEST_ASSERT_FALSE(kv.getBlob("pause_key", h, sizeof(h), len));
}

static void test_bearer_header() {
  TEST_ASSERT_EQUAL_STRING("abc", auth::bearerKey("Bearer abc"));
  TEST_ASSERT_EQUAL_STRING("abc", auth::bearerKey("bearer  abc"));
  TEST_ASSERT_EQUAL_STRING("", auth::bearerKey("Bearer "));
  for (const char* other : {"", "Bearer", "Basic YWRtaW46eA==", "abc", " Bearer abc"})
    TEST_ASSERT_NULL(auth::bearerKey(other));
  TEST_ASSERT_NULL(auth::bearerKey(nullptr));
}

int main(int, char**) {
  UNITY_BEGIN();
  RUN_TEST(test_placeholder_password_never_authenticates);
  RUN_TEST(test_setup_page_sets_the_first_password_without_the_code);
  RUN_TEST(test_first_password_can_be_retyped_until_wifi_joins);
  RUN_TEST(test_setup_page_never_replaces_an_existing_password);
  RUN_TEST(test_changing_the_password_ends_the_setup_window);
  RUN_TEST(test_stale_setup_marker_never_reopens_the_setup_page);
  RUN_TEST(test_write_order_survives_a_power_cut);
  RUN_TEST(test_failed_save_keeps_the_board_unclaimed);
  RUN_TEST(test_missing_or_weak_default_also_needs_setup_code);
  RUN_TEST(test_changed_password_is_hashed_and_survives_reboot);
  RUN_TEST(test_old_password_stops_working_after_change_even_if_cached);
  RUN_TEST(test_salts_differ_between_changes);
  RUN_TEST(test_login_guard_locks_out_with_backoff);
  RUN_TEST(test_locked_clients_cannot_be_evicted_by_others);
  RUN_TEST(test_one_client_cannot_lock_out_another);
  RUN_TEST(test_host_header_checks_block_dns_rebinding);
  RUN_TEST(test_origin_checks_block_cross_site_requests);
  RUN_TEST(test_url_origin_for_the_dashboard_csp);
  RUN_TEST(test_sessions_start_validate_and_revoke);
  RUN_TEST(test_sessions_expire_when_idle_and_after_max_age);
  RUN_TEST(test_new_login_replaces_least_recently_used_session);
  RUN_TEST(test_cookie_value_parsing);
  RUN_TEST(test_read_key_is_random_and_stored_only_as_a_hash);
  RUN_TEST(test_read_key_wrong_ones_are_refused);
  RUN_TEST(test_read_key_replace_and_remove);
  RUN_TEST(test_read_key_says_when_it_was_used);
  RUN_TEST(test_read_key_survives_a_password_change_and_is_no_password);
  RUN_TEST(test_pause_key_is_random_hashed_and_removable);
  RUN_TEST(test_the_two_keys_never_stand_in_for_each_other);
  RUN_TEST(test_what_opens_a_route_of_the_read_only_key);
  RUN_TEST(test_what_opens_a_route_of_the_pause_key);
  RUN_TEST(test_keys_stored_by_other_versions_are_found);
  RUN_TEST(test_bearer_header);
  return UNITY_END();
}
