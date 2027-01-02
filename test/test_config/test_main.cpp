// Tests for lib/core/config: defaults, validation of every field, NVS round trip,
// restart detection, and building the upstream chain from settings.

#include <unity.h>

#include <cstring>
#include <string>

#include "config/config.h"
#include "config/static_ip.h"
#include "fakes/mem_kv_store.h"

using config::AppConfig;
using config::Provider;
using config::SetResult;

void setUp() {}
void tearDown() {}

static void assertSet(SetResult want, AppConfig& c, const char* k, const char* v) {
  TEST_ASSERT_EQUAL_MESSAGE(static_cast<int>(want), static_cast<int>(config::setField(c, k, v)), k);
}

static void test_defaults_match_the_design() {
  AppConfig c;
  TEST_ASSERT_EQUAL(static_cast<int>(Provider::kCloudflare), static_cast<int>(c.primary));
  TEST_ASSERT_EQUAL(static_cast<int>(Provider::kQuad9), static_cast<int>(c.secondary));
  TEST_ASSERT_TRUE(c.plainFallback);
  TEST_ASSERT_TRUE(c.padding);
  TEST_ASSERT_TRUE(c.firefoxCanary);
  TEST_ASSERT_FALSE(c.icloudRelay);
  TEST_ASSERT_EQUAL_STRING("UTC0", c.timezone);
  TEST_ASSERT_TRUE(config::validate(c, nullptr));
}

static void test_field_validation() {
  AppConfig c;
  assertSet(SetResult::kOk, c, "up_pri", "quad9");
  assertSet(SetResult::kInvalid, c, "up_pri", "google");
  assertSet(SetResult::kOk, c, "up_plain", "0");
  TEST_ASSERT_FALSE(c.plainFallback);
  assertSet(SetResult::kInvalid, c, "up_plain", "maybe");
  assertSet(SetResult::kOk, c, "blk_ttl", "3600");
  assertSet(SetResult::kInvalid, c, "blk_ttl", "3601");
  assertSet(SetResult::kInvalid, c, "blk_ttl", "-1");
  assertSet(SetResult::kInvalid, c, "blk_ttl", "10s");
  assertSet(SetResult::kOk, c, "up_cip", "94.140.14.14");
  assertSet(SetResult::kInvalid, c, "up_cip", "94.140.14.256");
  assertSet(SetResult::kInvalid, c, "up_cip", "94.140.14");
  assertSet(SetResult::kInvalid, c, "up_cip", "1.2.3.4.");
  assertSet(SetResult::kOk, c, "up_cname", "dns.adguard-dns.com");
  assertSet(SetResult::kInvalid, c, "up_cname", "Bad Name");
  assertSet(SetResult::kInvalid, c, "up_cname", "<script>.example");
  assertSet(SetResult::kOk, c, "tz", "UTC0");
  assertSet(SetResult::kOk, c, "tz", "<+03>-3");  // offset-only form the dashboard suggests
  assertSet(SetResult::kInvalid, c, "tz", "UTC;rm -rf");
  assertSet(SetResult::kOk, c, "log", "3");
  assertSet(SetResult::kInvalid, c, "log", "9");
  assertSet(SetResult::kUnknownKey, c, "wifi_pass", "x");
}

// Values pasted into the dashboard often carry spaces (found on hardware: a pasted
// "192.0.2.1 " was rejected as "invalid value for up_cip").
static void test_values_are_trimmed() {
  AppConfig c;
  assertSet(SetResult::kOk, c, "up_cip", " 192.0.2.1 ");
  TEST_ASSERT_EQUAL_STRING("192.0.2.1", c.customIp);
  assertSet(SetResult::kOk, c, "up_cname", "\tcloudflare-dns.com\r\n");
  TEST_ASSERT_EQUAL_STRING("cloudflare-dns.com", c.customName);
  assertSet(SetResult::kOk, c, "up_pri", " custom");
  TEST_ASSERT_EQUAL(static_cast<int>(Provider::kCustom), static_cast<int>(c.primary));
  assertSet(SetResult::kOk, c, "blk_ttl", " 30 ");
  TEST_ASSERT_EQUAL(30u, c.blockedTtl);
  assertSet(SetResult::kOk, c, "up_cip", "   ");  // only spaces = cleared
  TEST_ASSERT_EQUAL_STRING("", c.customIp);
  assertSet(SetResult::kInvalid, c, "up_cip", "192.0 .2.1");  // inner spaces still invalid
  char longValue[200];
  memset(longValue, '1', sizeof(longValue) - 1);
  longValue[sizeof(longValue) - 1] = 0;
  assertSet(SetResult::kInvalid, c, "tz", longValue);
}

// What the owner reads instead of "invalid value for up_cip".
static void test_every_setting_has_a_plain_error_text() {
  TEST_ASSERT_EQUAL_STRING("Custom DNS address: enter numbers like 9.9.9.9.", config::fieldError("up_cip"));
  TEST_ASSERT_EQUAL_STRING("Time zone: that isn't a valid setting. Pick a city from the list.",
                           config::fieldError("tz"));
  const char* keys[] = {"hostname", "ip_mode",  "ip_addr",   "ip_mask",    "ip_gw",    "up_pri",    "up_sec",
                        "up_doh",   "up_plain", "up_cip",    "up_cip2",    "up_cname", "up_cdoh",   "pad",
                        "ad",       "blk_ttl",  "ff_canary", "icloud",     "priv_rev", "tz",        "log",
                        "rb_mode",  "rb_day",   "rb_time",   "qlog",       "help",     "btn_pause", "led",
                        "led_pin",  "cname",    "rebind",    "find_names", "cpu_mhz",  "stale"};
  const std::string tooLong(200, 'x');  // no setting takes this
  for (const char* k : keys) {
    AppConfig c;
    assertSet(SetResult::kInvalid, c, k, tooLong.c_str());  // still a setting
    const char* text = config::fieldError(k);
    TEST_ASSERT_NOT_NULL_MESSAGE(text, k);
    TEST_ASSERT_NULL_MESSAGE(strchr(text, '_'), k);  // no internal names
    TEST_ASSERT_EQUAL_MESSAGE('.', text[strlen(text) - 1], k);
  }
  TEST_ASSERT_EQUAL_STRING("Unknown setting.", config::fieldError("wifi_pass"));
  TEST_ASSERT_EQUAL_STRING("Unknown setting.", config::fieldError(nullptr));
}

static void test_the_light_takes_two_pins_only() {
  AppConfig c;
  for (const char* bad : {"35", "36", "37", "0", "19", "43", "304", "294", "-38", "", "38.0", "x"}) {
    assertSet(SetResult::kInvalid, c, "led_pin", bad);
    TEST_ASSERT_EQUAL(48, c.lightPin);
  }
  assertSet(SetResult::kOk, c, "led_pin", "38");
  assertSet(SetResult::kInvalid, c, "led", "on");
  MemKvStore kv;  // a value this version doesn't know
  TEST_ASSERT_TRUE(config::save(kv, c));
  kv.setU32("led_pin", 37);
  kv.setString("led", "party");
  AppConfig back;
  TEST_ASSERT_TRUE(config::load(kv, back));
  TEST_ASSERT_EQUAL(48, back.lightPin);
  TEST_ASSERT_TRUE(back.light == diag::LightMode::kOff);
}

static void test_cross_field_validation() {
  AppConfig c;
  const char* why = nullptr;
  c.secondary = Provider::kCloudflare;
  TEST_ASSERT_FALSE(config::validate(c, &why));
  TEST_ASSERT_EQUAL_STRING("The main and the backup DNS provider must be different.", why);
  c = AppConfig{};
  c.primary = Provider::kNone;
  TEST_ASSERT_FALSE(config::validate(c, &why));
  TEST_ASSERT_EQUAL_STRING("Choose a main DNS provider.", why);
  c = AppConfig{};
  c.secondary = Provider::kCustom;
  TEST_ASSERT_FALSE(config::validate(c, &why));
  TEST_ASSERT_EQUAL_STRING("Your own DNS provider needs an address and a server name.", why);
  strcpy(c.customIp, "94.140.14.14");
  strcpy(c.customName, "dns.adguard-dns.com");
  TEST_ASSERT_TRUE(config::validate(c, &why));
}

static void test_round_trip_through_nvs() {
  MemKvStore kv;
  AppConfig c;
  config::setField(c, "up_pri", "quad9");
  config::setField(c, "up_sec", "cloudflare");
  config::setField(c, "blk_ttl", "42");
  config::setField(c, "icloud", "1");
  TEST_ASSERT_FALSE(c.helpPage);  // reachable without a login: only if the owner wants it
  config::setField(c, "help", "true");
  // An update turns none of these on.
  TEST_ASSERT_FALSE(c.buttonPause);
  TEST_ASSERT_TRUE(c.light == diag::LightMode::kOff);
  TEST_ASSERT_EQUAL(48, c.lightPin);
  config::setField(c, "btn_pause", "1");
  config::setField(c, "led", "problems");
  config::setField(c, "led_pin", "38");
  config::setField(c, "tz", "UTC0");
  TEST_ASSERT_TRUE(c.findNames);
  config::setField(c, "find_names", "0");
  TEST_ASSERT_FALSE(config::requiresRestart(AppConfig{}, [] {
    AppConfig off;
    off.findNames = false;
    return off;
  }()));
  TEST_ASSERT_TRUE(c.serveStale);
  config::setField(c, "stale", "0");
  TEST_ASSERT_FALSE(config::requiresRestart(AppConfig{}, [] {
    AppConfig off;
    off.serveStale = false;
    return off;
  }()));
  TEST_ASSERT_TRUE(c.checks.cname);    // disguised trackers: on, also after an update from 0.10.0
  TEST_ASSERT_FALSE(c.checks.rebind);  // would stop Plex and home servers with a public name
  config::setField(c, "cname", "0");
  config::setField(c, "rebind", "1");
  TEST_ASSERT_FALSE(config::requiresRestart(AppConfig{}, [] {
    AppConfig other;
    other.checks = {false, true};
    return other;
  }()));
  TEST_ASSERT_TRUE(config::save(kv, c));
  AppConfig back;
  TEST_ASSERT_TRUE(config::load(kv, back));
  TEST_ASSERT_EQUAL(static_cast<int>(Provider::kQuad9), static_cast<int>(back.primary));
  TEST_ASSERT_EQUAL_UINT32(42, back.blockedTtl);
  TEST_ASSERT_TRUE(back.icloudRelay);
  TEST_ASSERT_TRUE(back.helpPage);
  TEST_ASSERT_TRUE(back.buttonPause);
  TEST_ASSERT_TRUE(back.light == diag::LightMode::kProblems);
  TEST_ASSERT_EQUAL(38, back.lightPin);
  TEST_ASSERT_FALSE(config::requiresRestart(AppConfig{}, [] {
    AppConfig on;
    on.buttonPause = true;
    on.light = diag::LightMode::kAlways;
    on.lightPin = 38;
    return on;
  }()));
  TEST_ASSERT_FALSE(back.findNames);
  TEST_ASSERT_FALSE(back.serveStale);
  TEST_ASSERT_FALSE(back.checks.cname);
  TEST_ASSERT_TRUE(back.checks.rebind);
  TEST_ASSERT_EQUAL_STRING("UTC0", back.timezone);
  TEST_ASSERT_FALSE(config::requiresRestart(c, back));
}

static void test_load_handles_empty_future_and_corrupt_stores() {
  MemKvStore kv;
  AppConfig c;
  TEST_ASSERT_TRUE(config::load(kv, c));  // nothing saved: defaults
  TEST_ASSERT_EQUAL(static_cast<int>(Provider::kCloudflare), static_cast<int>(c.primary));
  kv.setU32("cfg_ver", 99);  // written by newer firmware
  TEST_ASSERT_FALSE(config::load(kv, c));
  kv.setU32("cfg_ver", 1);
  kv.setString("up_pri", "quad9");
  kv.setString("up_sec", "quad9");  // impossible: only that is repaired
  AppConfig d;
  TEST_ASSERT_TRUE(config::load(kv, d));
  TEST_ASSERT_EQUAL(static_cast<int>(Provider::kQuad9), static_cast<int>(d.primary));
  TEST_ASSERT_EQUAL(static_cast<int>(Provider::kCloudflare), static_cast<int>(d.secondary));
}

static void test_bad_upstreams_reset_nothing_else() {
  // save() writes key by key: power lost while swapping the upstreams leaves both the same.
  MemKvStore kv;
  kv.setU32("cfg_ver", 1);
  kv.setString("up_pri", "quad9");
  kv.setString("up_sec", "quad9");
  kv.setString("tz", "CET-1CEST,M3.5.0,M10.5.0/3");
  kv.setString("hostname", "adblock-02");
  AppConfig c;
  TEST_ASSERT_TRUE(config::load(kv, c));
  TEST_ASSERT_EQUAL_STRING("adblock-02", c.hostname);
  TEST_ASSERT_EQUAL(static_cast<int>(Provider::kQuad9), static_cast<int>(c.primary));
  TEST_ASSERT_EQUAL(static_cast<int>(Provider::kCloudflare), static_cast<int>(c.secondary));
  TEST_ASSERT_EQUAL_STRING("CET-1CEST,M3.5.0,M10.5.0/3", c.timezone);
}

static void test_restart_needed_only_for_dns_settings() {
  AppConfig a, b;
  strcpy(b.timezone, "UTC0");
  b.logLevel = 3;
  TEST_ASSERT_FALSE(config::requiresRestart(a, b));
  b.plainFallback = false;
  TEST_ASSERT_TRUE(config::requiresRestart(a, b));
}

static void test_cpu_speed() {
  AppConfig c, defaults;
  TEST_ASSERT_EQUAL(240, c.cpuMhz);
  for (const char* bad : {"80", "120", "0", "161", "160.0", "160MHz", "-160", "65536", ""}) {
    assertSet(SetResult::kInvalid, c, "cpu_mhz", bad);
    TEST_ASSERT_EQUAL(240, c.cpuMhz);
  }
  assertSet(SetResult::kOk, c, "cpu_mhz", "160");
  TEST_ASSERT_TRUE(config::requiresRestart(defaults, c));
  TEST_ASSERT_FALSE(config::requiresRestart(c, c));
  MemKvStore kv;
  TEST_ASSERT_TRUE(config::save(kv, c));
  AppConfig loaded;
  TEST_ASSERT_TRUE(config::load(kv, loaded));
  TEST_ASSERT_EQUAL(160, loaded.cpuMhz);
  assertSet(SetResult::kOk, loaded, "cpu_mhz", "240");
  TEST_ASSERT_TRUE(config::requiresRestart(c, loaded));
  kv.setU32("cpu_mhz", 120);
  AppConfig corrupt;
  TEST_ASSERT_TRUE(config::load(kv, corrupt));
  TEST_ASSERT_EQUAL(240, corrupt.cpuMhz);
  MemKvStore old;
  old.setU32("cfg_ver", 1);
  TEST_ASSERT_TRUE(config::load(old, defaults));
  TEST_ASSERT_EQUAL(240, defaults.cpuMhz);
  c.cpuMhz = 80;
  TEST_ASSERT_FALSE(config::validate(c, nullptr));
}

static void test_device_hostname() {
  AppConfig original, c;
  TEST_ASSERT_EQUAL_STRING("s3adblock", c.hostname);
  assertSet(SetResult::kOk, c, "hostname", "  AdBlock-02  ");
  TEST_ASSERT_EQUAL_STRING("adblock-02", c.hostname);
  TEST_ASSERT_TRUE(config::requiresRestart(original, c));
  TEST_ASSERT_FALSE(config::requiresRestart(c, c));
  const char* invalid[] = {"",
                           "-",
                           "-adblock",
                           "adblock-",
                           "adblock.local",
                           "a b",
                           "a_b",
                           "a/b",
                           "a:80",
                           "<script>",
                           "a@b",
                           "é",
                           "abcdefghijklmnopqrstuvwxyz123456"};
  for (const char* name : invalid) {
    assertSet(SetResult::kInvalid, c, "hostname", name);
    TEST_ASSERT_EQUAL_STRING("adblock-02", c.hostname);
  }
  assertSet(SetResult::kOk, c, "hostname", "a");
  assertSet(SetResult::kOk, c, "hostname", "abcdefghijklmnopqrstuvwxyz12345");
  TEST_ASSERT_EQUAL_UINT32(config::kHostnameMax, strlen(c.hostname));
  MemKvStore kv;
  TEST_ASSERT_TRUE(config::save(kv, c));
  AppConfig back;
  TEST_ASSERT_TRUE(config::load(kv, back));
  TEST_ASSERT_EQUAL_STRING(c.hostname, back.hostname);
  TEST_ASSERT_FALSE(config::requiresRestart(c, back));
  kv.setString("hostname", "bad.local");
  AppConfig corrupt;
  TEST_ASSERT_TRUE(config::load(kv, corrupt));
  TEST_ASSERT_EQUAL_STRING("s3adblock", corrupt.hostname);
  MemKvStore old;
  old.setU32("cfg_ver", 1);
  AppConfig legacy;
  TEST_ASSERT_TRUE(config::load(old, legacy));
  TEST_ASSERT_EQUAL_STRING("s3adblock", legacy.hostname);
}

static void test_default_chain_order() {
  AppConfig c;
  config::Endpoint e[8];
  const size_t n = config::buildChain(c, e, 8);
  TEST_ASSERT_EQUAL(8, n);
  const char* names[] = {"cloudflare-dot", "cloudflare-dot-2", "quad9-dot",      "quad9-dot-2",
                         "cloudflare-doh", "cloudflare-doh-2", "cloudflare-udp", "quad9-udp"};
  for (size_t i = 0; i < n; i++) TEST_ASSERT_EQUAL_STRING(names[i], e[i].name);
  TEST_ASSERT_EQUAL_STRING("1.1.1.1", e[0].ip);
  TEST_ASSERT_EQUAL_STRING("cloudflare-dns.com", e[0].verifyName);
  TEST_ASSERT_EQUAL(853, e[0].port);
  TEST_ASSERT_EQUAL_STRING("dns.quad9.net", e[2].verifyName);
  TEST_ASSERT_EQUAL(static_cast<int>(upstream::TransportKind::kDoH), static_cast<int>(e[4].kind));
  TEST_ASSERT_EQUAL(443, e[4].port);
  TEST_ASSERT_EQUAL(static_cast<int>(upstream::TransportKind::kUdp), static_cast<int>(e[6].kind));
  TEST_ASSERT_EQUAL(53, e[6].port);
}

static void test_chain_respects_fallback_switches_and_custom_provider() {
  AppConfig c;
  c.plainFallback = false;
  c.dohFallback = false;
  config::Endpoint e[8];
  TEST_ASSERT_EQUAL(4, config::buildChain(c, e, 8));  // DoT only: strict privacy
  c = AppConfig{};
  c.primary = Provider::kCustom;
  c.secondary = Provider::kNone;
  strcpy(c.customIp, "94.140.14.14");
  strcpy(c.customName, "dns.adguard-dns.com");
  c.customDoh = true;
  const size_t n = config::buildChain(c, e, 8);
  TEST_ASSERT_EQUAL(3, n);  // one DoT (no second IP), one DoH, one plain
  TEST_ASSERT_EQUAL_STRING("custom-dot", e[0].name);
  TEST_ASSERT_EQUAL_STRING("dns.adguard-dns.com", e[0].verifyName);
  TEST_ASSERT_EQUAL_STRING("custom-doh", e[1].name);
  TEST_ASSERT_EQUAL_STRING("custom-udp", e[2].name);
  TEST_ASSERT_EQUAL(2, config::buildChain(c, e, 2));  // respects the output limit
}

static AppConfig withStatic(const char* addr, const char* mask, const char* gw) {
  AppConfig c;
  assertSet(SetResult::kOk, c, "ip_mode", "static");
  assertSet(SetResult::kOk, c, "ip_addr", addr);
  assertSet(SetResult::kOk, c, "ip_mask", mask);
  assertSet(SetResult::kOk, c, "ip_gw", gw);
  return c;
}

static void test_static_ip_validation() {
  const char* why = nullptr;
  TEST_ASSERT_FALSE(AppConfig{}.ip.enabled);  // DHCP by default
  TEST_ASSERT_TRUE(config::validate(withStatic("192.168.1.50", "255.255.255.0", "192.168.1.1"), &why));
  TEST_ASSERT_TRUE(config::validate(withStatic("10.0.3.9", "255.255.252.0", "10.0.0.1"), &why));
  TEST_ASSERT_TRUE(config::validate(withStatic("172.16.0.2", "255.255.255.252", "172.16.0.1"), &why));
  struct {
    const char *addr, *mask, *gw;
  } bad[] = {
      {"", "255.255.255.0", "192.168.1.1"},
      {"192.168.1.50", "", "192.168.1.1"},
      {"192.168.1.50", "255.255.255.0", ""},
      {"8.8.8.8", "255.255.255.0", "8.8.8.1"},              // public
      {"127.0.0.2", "255.0.0.0", "127.0.0.1"},              // loopback
      {"169.254.1.2", "255.255.0.0", "169.254.1.1"},        // link-local
      {"192.168.1.50", "255.255.255.0", "192.168.2.1"},     // gateway elsewhere
      {"192.168.1.50", "255.255.255.0", "192.168.1.50"},    // its own gateway
      {"192.168.1.0", "255.255.255.0", "192.168.1.1"},      // network address
      {"192.168.1.255", "255.255.255.0", "192.168.1.1"},    // broadcast address
      {"192.168.1.50", "255.255.255.0", "192.168.1.255"},   // broadcast gateway
      {"192.168.1.50", "255.255.255.0", "192.168.1.0"},     // network gateway
      {"192.168.1.50", "255.0.255.0", "192.168.1.1"},       // holes in the mask
      {"192.168.1.50", "0.0.0.0", "192.168.1.1"},           // too wide
      {"10.0.0.5", "254.0.0.0", "10.0.0.1"},                // wider than /8
      {"192.168.1.50", "255.255.255.254", "192.168.1.51"},  // no host addresses
      {"192.168.1.50", "255.255.255.255", "192.168.1.50"},
      {"192.168.1.050", "255.255.255.0", "192.168.1.1"},  // octal in a browser's address bar
  };
  for (const auto& b : bad) {
    why = nullptr;
    TEST_ASSERT_FALSE_MESSAGE(config::validate(withStatic(b.addr, b.mask, b.gw), &why), b.addr);
    TEST_ASSERT_NOT_NULL(why);
  }
  AppConfig c;
  assertSet(SetResult::kInvalid, c, "ip_mode", "auto");
  assertSet(SetResult::kInvalid, c, "ip_addr", "192.168.1.256");
  // With DHCP the saved fields don't matter: they are unused.
  assertSet(SetResult::kOk, c, "ip_addr", "8.8.8.8");
  TEST_ASSERT_TRUE(config::validate(c, nullptr));
}

static void test_static_ip_saved_and_a_corrupt_one_means_dhcp() {
  MemKvStore kv;
  AppConfig c = withStatic("192.168.1.50", "255.255.255.0", "192.168.1.1");
  assertSet(SetResult::kOk, c, "blk_ttl", "42");
  TEST_ASSERT_TRUE(config::save(kv, c));
  AppConfig back;
  TEST_ASSERT_TRUE(config::load(kv, back));
  TEST_ASSERT_TRUE(back.ip.enabled);
  TEST_ASSERT_EQUAL_STRING("192.168.1.50", back.ip.address);
  TEST_ASSERT_EQUAL_STRING("255.255.255.0", back.ip.mask);
  TEST_ASSERT_EQUAL_STRING("192.168.1.1", back.ip.gateway);
  kv.setString("ip_gw", "10.0.0.1");
  AppConfig corrupt;
  TEST_ASSERT_TRUE(config::load(kv, corrupt));
  TEST_ASSERT_FALSE(corrupt.ip.enabled);
  TEST_ASSERT_EQUAL_UINT32(42, corrupt.blockedTtl);  // the other settings survive
}

static void test_bad_upstreams_do_not_reset_the_static_ip() {
  MemKvStore kv;
  TEST_ASSERT_TRUE(config::save(kv, withStatic("192.168.1.50", "255.255.255.0", "192.168.1.1")));
  kv.setString("up_sec", "cloudflare");  // same as the primary: invalid combination
  AppConfig c;
  TEST_ASSERT_TRUE(config::load(kv, c));
  TEST_ASSERT_TRUE(c.ip.enabled);
  TEST_ASSERT_EQUAL_STRING("192.168.1.50", c.ip.address);
}

static void test_static_ip_changes_need_a_restart() {
  const AppConfig a = withStatic("192.168.1.50", "255.255.255.0", "192.168.1.1");
  TEST_ASSERT_TRUE(config::requiresRestart(AppConfig{}, a));
  TEST_ASSERT_FALSE(config::requiresRestart(a, a));
  TEST_ASSERT_TRUE(config::requiresRestart(a, withStatic("192.168.1.51", "255.255.255.0", "192.168.1.1")));
  AppConfig dhcp = a;
  assertSet(SetResult::kOk, dhcp, "ip_mode", "dhcp");
  TEST_ASSERT_TRUE(config::requiresRestart(a, dhcp));
  AppConfig prefill = dhcp;  // unused fields changed while on DHCP: nothing to apply
  assertSet(SetResult::kOk, prefill, "ip_addr", "192.168.1.77");
  TEST_ASSERT_FALSE(config::requiresRestart(dhcp, prefill));
}

// The trial: what a reboot does with a saved static address.
static AppConfig bootWith(MemKvStore& kv, config::StaticIpTrial& trial) {
  AppConfig c;
  config::load(kv, c);
  trial.onBoot(c);
  return c;
}

static void assertStoredMode(const MemKvStore& kv, const char* want) {
  char mode[8] = "";
  TEST_ASSERT_TRUE(kv.getString("ip_mode", mode, sizeof(mode)));
  TEST_ASSERT_EQUAL_STRING(want, mode);
}

static AppConfig startTrial(MemKvStore& kv) {
  const AppConfig c = withStatic("192.168.1.50", "255.255.255.0", "192.168.1.1");
  config::StaticIpTrial t(kv);
  TEST_ASSERT_TRUE(t.prepare(c.ip));
  TEST_ASSERT_TRUE(config::save(kv, c));
  return c;
}

static void test_static_ip_is_kept_after_a_login() {
  MemKvStore kv;
  startTrial(kv);
  config::StaticIpTrial t(kv);
  TEST_ASSERT_TRUE(bootWith(kv, t).ip.enabled);
  TEST_ASSERT_TRUE(t.active());
  TEST_ASSERT_TRUE(t.keep());
  TEST_ASSERT_FALSE(t.active());
  TEST_ASSERT_FALSE(t.expired(0xFFFFFFFF));
  config::StaticIpTrial next(kv);
  TEST_ASSERT_TRUE(bootWith(kv, next).ip.enabled);  // for good
  TEST_ASSERT_FALSE(next.active());
}

static void test_static_ip_trial_ends_after_ten_minutes_on_wifi() {
  MemKvStore kv;
  startTrial(kv);
  config::StaticIpTrial t(kv);
  TEST_ASSERT_TRUE(bootWith(kv, t).ip.enabled);
  TEST_ASSERT_FALSE(t.expired(0xFFFFFF00));  // first check starts the clock; wraps below
  TEST_ASSERT_FALSE(t.expired(0xFFFFFF00 + config::StaticIpTrial::kTrialMs - 1));
  TEST_ASSERT_TRUE(t.expired(0xFFFFFF00 + config::StaticIpTrial::kTrialMs));
  TEST_ASSERT_FALSE(t.keep());  // too late: the board is on its way back to DHCP
  assertStoredMode(kv, "dhcp");
  config::StaticIpTrial next(kv);
  TEST_ASSERT_FALSE(bootWith(kv, next).ip.enabled);
  TEST_ASSERT_FALSE(next.active());
}

static void test_restart_during_the_trial_returns_to_dhcp() {
  MemKvStore kv;
  startTrial(kv);
  config::StaticIpTrial first(kv);
  TEST_ASSERT_TRUE(bootWith(kv, first).ip.enabled);
  config::StaticIpTrial second(kv);
  TEST_ASSERT_FALSE(bootWith(kv, second).ip.enabled);
  assertStoredMode(kv, "dhcp");
  config::StaticIpTrial third(kv);
  const AppConfig c = bootWith(kv, third);
  TEST_ASSERT_FALSE(c.ip.enabled);                         // stays on DHCP
  TEST_ASSERT_EQUAL_STRING("192.168.1.50", c.ip.address);  // only the mode changes
}

static void test_static_ip_trial_with_a_broken_nvs_uses_dhcp() {
  MemKvStore kv;
  startTrial(kv);
  kv.failWrites = true;  // can't record the attempt: a lockout couldn't end by a restart
  config::StaticIpTrial t(kv);
  TEST_ASSERT_FALSE(bootWith(kv, t).ip.enabled);
  TEST_ASSERT_FALSE(t.active());
  TEST_ASSERT_FALSE(t.prepare(withStatic("192.168.1.9", "255.255.255.0", "192.168.1.1").ip));
}

static void test_failed_keep_goes_on_with_the_trial() {
  MemKvStore kv;
  startTrial(kv);
  config::StaticIpTrial t(kv);
  bootWith(kv, t);
  kv.failWrites = true;
  TEST_ASSERT_FALSE(t.keep());
  TEST_ASSERT_TRUE(t.active());
  kv.failWrites = false;
  TEST_ASSERT_TRUE(t.keep());  // the next login
  config::StaticIpTrial next(kv);
  TEST_ASSERT_TRUE(bootWith(kv, next).ip.enabled);
}

static void test_failed_change_leaves_a_confirmed_address_alone() {
  MemKvStore kv;
  startTrial(kv);
  config::StaticIpTrial t(kv);
  bootWith(kv, t);
  TEST_ASSERT_TRUE(t.keep());
  // A change to another address: the marker is written, saving the settings fails.
  TEST_ASSERT_TRUE(t.prepare(withStatic("192.168.1.60", "255.255.255.0", "192.168.1.1").ip));
  config::StaticIpTrial next(kv);
  const AppConfig c = bootWith(kv, next);
  TEST_ASSERT_TRUE(c.ip.enabled);
  TEST_ASSERT_EQUAL_STRING("192.168.1.50", c.ip.address);
  TEST_ASSERT_FALSE(next.active());
}

static void test_use_dhcp_drops_static_ip_and_trial() {
  MemKvStore kv;
  startTrial(kv);
  TEST_ASSERT_TRUE(config::useDhcp(kv));
  config::StaticIpTrial t(kv);
  TEST_ASSERT_FALSE(bootWith(kv, t).ip.enabled);
  const size_t before = kv.writes;
  TEST_ASSERT_TRUE(config::useDhcp(kv));  // already DHCP: no write
  TEST_ASSERT_EQUAL_UINT32(before, kv.writes);
  // A mode that can't be read may still say "static" at the next start.
  MemKvStore unreadable;
  unreadable.setString("ip_mode", "static, but too long");
  TEST_ASSERT_TRUE(config::useDhcp(unreadable));
  char mode[8] = "";
  TEST_ASSERT_TRUE(unreadable.getString("ip_mode", mode, sizeof(mode)));
  TEST_ASSERT_EQUAL_STRING("dhcp", mode);
  unreadable.setString("ip_mode", "static, but too long");
  unreadable.failWrites = true;
  TEST_ASSERT_FALSE(config::useDhcp(unreadable));  // and the caller hears if that fails
}

static void test_query_log_level() {
  AppConfig c;
  TEST_ASSERT_EQUAL(static_cast<int>(diag::QueryLogLevel::kFull), static_cast<int>(c.queryLog));
  assertSet(SetResult::kInvalid, c, "qlog", "");
  assertSet(SetResult::kInvalid, c, "qlog", "FULL");
  assertSet(SetResult::kInvalid, c, "qlog", "2");
  assertSet(SetResult::kOk, c, "qlog", " anon ");
  TEST_ASSERT_EQUAL(static_cast<int>(diag::QueryLogLevel::kAnon), static_cast<int>(c.queryLog));
  assertSet(SetResult::kOk, c, "qlog", "off");
  TEST_ASSERT_FALSE(config::requiresRestart(AppConfig{}, c));  // applied live
  MemKvStore kv;
  TEST_ASSERT_TRUE(config::save(kv, c));
  AppConfig back;
  TEST_ASSERT_TRUE(config::load(kv, back));
  TEST_ASSERT_EQUAL(static_cast<int>(diag::QueryLogLevel::kOff), static_cast<int>(back.queryLog));
  // Settings from before the log existed.
  MemKvStore old;
  old.setU32("cfg_ver", 1);
  AppConfig fromOld;
  TEST_ASSERT_TRUE(config::load(old, fromOld));
  TEST_ASSERT_EQUAL(static_cast<int>(diag::QueryLogLevel::kFull), static_cast<int>(fromOld.queryLog));
  // An impossible pair of providers must not switch the log back on.
  kv.setString("up_pri", "quad9");
  kv.setString("up_sec", "quad9");
  AppConfig reset;
  TEST_ASSERT_TRUE(config::load(kv, reset));
  TEST_ASSERT_EQUAL(static_cast<int>(Provider::kQuad9), static_cast<int>(reset.primary));
  TEST_ASSERT_EQUAL(static_cast<int>(Provider::kCloudflare), static_cast<int>(reset.secondary));
  TEST_ASSERT_EQUAL(static_cast<int>(diag::QueryLogLevel::kOff), static_cast<int>(reset.queryLog));
}

// Settings that differ from every default, as far as a wrong reset would show.
static AppConfig ownSettings(Provider primary, Provider secondary) {
  AppConfig c;
  c.primary = primary;
  c.secondary = secondary;
  c.plainFallback = false;
  c.dohFallback = false;
  c.blockedTtl = 42;
  c.icloudRelay = true;
  c.queryLog = diag::QueryLogLevel::kOff;
  strcpy(c.timezone, "GMT0BST");
  strcpy(c.hostname, "box");
  return c;
}

static void assertOwnSettings(const AppConfig& c) {
  const char* why = nullptr;
  TEST_ASSERT_TRUE_MESSAGE(config::validate(c, &why), why);
  AppConfig want = ownSettings(c.primary, c.secondary);
  strcpy(want.customIp, c.customIp);
  strcpy(want.customName, c.customName);
  TEST_ASSERT_FALSE(config::requiresRestart(want, c));  // plain DNS stays off
  TEST_ASSERT_EQUAL_STRING("GMT0BST", c.timezone);
  TEST_ASSERT_EQUAL(static_cast<int>(diag::QueryLogLevel::kOff), static_cast<int>(c.queryLog));
}

static void test_a_power_cut_while_the_providers_are_saved() {
  const Provider kCf = Provider::kCloudflare, kQ9 = Provider::kQuad9, kOwn = Provider::kCustom;
  const struct {
    Provider from[2], to[2];
  } changes[] = {{{kCf, kQ9}, {kQ9, kCf}},  {{kQ9, kCf}, {kCf, kQ9}},   {{kCf, kQ9}, {kOwn, kCf}},
                 {{kQ9, kCf}, {kCf, kOwn}}, {{kOwn, kQ9}, {kQ9, kOwn}}, {{kCf, Provider::kNone}, {kQ9, kCf}}};
  for (const auto& ch : changes) {
    const bool swap =
        ch.from[0] == ch.to[1] && ch.from[1] == ch.to[0] && ch.from[0] != kOwn && ch.to[0] != kOwn;
    AppConfig before = ownSettings(ch.from[0], ch.from[1]), after = ownSettings(ch.to[0], ch.to[1]);
    if (ch.from[0] == kOwn) {
      strcpy(before.customIp, "9.9.9.11");
      strcpy(before.customName, "dns.example.net");
    }
    if (ch.to[0] == kOwn || ch.to[1] == kOwn) {
      strcpy(after.customIp, "9.9.9.11");
      strcpy(after.customName, "dns.example.net");
    }
    MemKvStore count;
    TEST_ASSERT_TRUE(config::save(count, before));
    const size_t writes = count.writes;  // of one save
    for (size_t cut = 0; cut <= writes; cut++) {
      MemKvStore kv;
      TEST_ASSERT_TRUE(config::save(kv, before));
      kv.failAfter = kv.writes + cut;
      const bool saved = config::save(kv, after);
      TEST_ASSERT_EQUAL(cut == writes, saved && cut == writes);
      AppConfig c;
      TEST_ASSERT_TRUE(config::load(kv, c));
      assertOwnSettings(c);
      if (cut == 0) TEST_ASSERT_EQUAL(static_cast<int>(ch.from[0]), static_cast<int>(c.primary));
      if (cut > 0 && ch.to[0] != kOwn)
        TEST_ASSERT_EQUAL(static_cast<int>(ch.to[0]), static_cast<int>(c.primary));
      if (cut > 0 && swap) TEST_ASSERT_EQUAL(static_cast<int>(ch.to[1]), static_cast<int>(c.secondary));
    }
  }
}

static void test_impossible_providers_are_repaired() {
  const struct {
    const char *primary, *secondary;
    Provider want[2];
  } cases[] = {{"none", "none", {Provider::kCloudflare, Provider::kNone}},
               {"none", "cloudflare", {Provider::kQuad9, Provider::kCloudflare}},
               {"custom", "custom", {Provider::kCloudflare, Provider::kQuad9}},
               {"custom", "cloudflare", {Provider::kQuad9, Provider::kCloudflare}},
               {"cloudflare", "custom", {Provider::kCloudflare, Provider::kQuad9}},
               {"cloudflare", "none", {Provider::kCloudflare, Provider::kNone}}};  // nothing to repair
  for (const auto& t : cases) {
    MemKvStore kv;
    TEST_ASSERT_TRUE(config::save(kv, ownSettings(Provider::kCloudflare, Provider::kQuad9)));
    kv.setString("up_pri", t.primary);
    kv.setString("up_sec", t.secondary);
    AppConfig c;
    TEST_ASSERT_TRUE(config::load(kv, c));
    assertOwnSettings(c);
    TEST_ASSERT_EQUAL_MESSAGE(static_cast<int>(t.want[0]), static_cast<int>(c.primary), t.primary);
    TEST_ASSERT_EQUAL_MESSAGE(static_cast<int>(t.want[1]), static_cast<int>(c.secondary), t.primary);
  }
}

int main(int, char**) {
  UNITY_BEGIN();
  RUN_TEST(test_query_log_level);
  RUN_TEST(test_a_power_cut_while_the_providers_are_saved);
  RUN_TEST(test_impossible_providers_are_repaired);
  RUN_TEST(test_defaults_match_the_design);
  RUN_TEST(test_field_validation);
  RUN_TEST(test_values_are_trimmed);
  RUN_TEST(test_every_setting_has_a_plain_error_text);
  RUN_TEST(test_the_light_takes_two_pins_only);
  RUN_TEST(test_cross_field_validation);
  RUN_TEST(test_round_trip_through_nvs);
  RUN_TEST(test_load_handles_empty_future_and_corrupt_stores);
  RUN_TEST(test_bad_upstreams_reset_nothing_else);
  RUN_TEST(test_restart_needed_only_for_dns_settings);
  RUN_TEST(test_device_hostname);
  RUN_TEST(test_cpu_speed);
  RUN_TEST(test_default_chain_order);
  RUN_TEST(test_chain_respects_fallback_switches_and_custom_provider);
  RUN_TEST(test_static_ip_validation);
  RUN_TEST(test_static_ip_saved_and_a_corrupt_one_means_dhcp);
  RUN_TEST(test_bad_upstreams_do_not_reset_the_static_ip);
  RUN_TEST(test_static_ip_changes_need_a_restart);
  RUN_TEST(test_static_ip_is_kept_after_a_login);
  RUN_TEST(test_static_ip_trial_ends_after_ten_minutes_on_wifi);
  RUN_TEST(test_restart_during_the_trial_returns_to_dhcp);
  RUN_TEST(test_static_ip_trial_with_a_broken_nvs_uses_dhcp);
  RUN_TEST(test_failed_keep_goes_on_with_the_trial);
  RUN_TEST(test_failed_change_leaves_a_confirmed_address_alone);
  RUN_TEST(test_use_dhcp_drops_static_ip_and_trial);
  return UNITY_END();
}
