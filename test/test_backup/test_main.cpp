// Tests for the settings file (lib/core/config/backup), the reboot-schedule settings
// keys in lib/core/config, and rule-domain normalisation (lib/core/rules/rule_domain).

#include <unity.h>

#include <cstring>
#include <initializer_list>
#include <memory>
#include <string>

#include "config/backup.h"
#include "config/config.h"
#include "fakes/heap_memory.h"
#include "fakes/mem_kv_store.h"
#include "rules/rule_domain.h"
#include "rules/rule_list.h"

using config::AppConfig;
using config::Backup;
using config::SetResult;
using sched::RebootMode;

void setUp() {}
void tearDown() {}

static uint32_t ip(uint8_t a, uint8_t b, uint8_t c, uint8_t d) {
  const uint8_t bytes[4] = {a, b, c, d};
  uint32_t v;
  memcpy(&v, bytes, 4);
  return v;
}

static bool parse(const std::string& text, Backup& out, char* why = nullptr, size_t cap = 0,
                  const AppConfig& current = AppConfig{}) {
  static char sink[config::kMaxWhy];
  if (!why) why = sink, cap = sizeof(sink);
  return config::parseBackup(text.data(), text.size(), current, out, why, cap, HeapMemory::get());
}

static std::string write(const Backup& b, const config::BackupMeta& meta = config::BackupMeta{}) {
  util::TextBlock out(HeapMemory::get());
  config::writeBackup(b, meta, out);
  TEST_ASSERT_TRUE(out.ok());
  return str(out);
}

static rules::RuleListPtr ruleList(std::initializer_list<const char*> names) {
  auto list = std::make_shared<rules::RuleList>(HeapMemory::get());
  for (const char* n : names) list->add({n, strlen(n)});
  return list;
}

static std::string textOf(const rules::RuleListPtr& l) {
  return l && l->bytes() ? std::string(l->text(), l->bytes()) : "";
}

static size_t countOf(const rules::RuleListPtr& l) {
  return l ? l->count() : 0;
}

static std::string wrap(const std::string& body) {
  return "{\"format\":\"esp32-s3-adblock-settings\",\"version\":1" + (body.empty() ? "" : "," + body) + "}";
}

static void expectError(const std::string& text, const char* fragment) {
  Backup b;
  char why[config::kMaxWhy];
  TEST_ASSERT_FALSE_MESSAGE(parse(text, b, why, sizeof(why)), text.c_str());
  TEST_ASSERT_NOT_NULL_MESSAGE(strstr(why, fragment), why);
}

// ---- config: reboot keys --------------------------------------------------------

static void test_reboot_settings_keys() {
  AppConfig c;
  TEST_ASSERT_EQUAL(static_cast<int>(RebootMode::kOff), static_cast<int>(c.reboot.mode));
  TEST_ASSERT_EQUAL(SetResult::kOk, config::setField(c, "rb_mode", "weekly"));
  TEST_ASSERT_EQUAL(SetResult::kOk, config::setField(c, "rb_day", "6"));
  TEST_ASSERT_EQUAL(SetResult::kOk, config::setField(c, "rb_time", " 03:45 "));
  TEST_ASSERT_EQUAL(static_cast<int>(RebootMode::kWeekly), static_cast<int>(c.reboot.mode));
  TEST_ASSERT_EQUAL(6, c.reboot.weekday);
  TEST_ASSERT_EQUAL(3, c.reboot.hour);
  TEST_ASSERT_EQUAL(45, c.reboot.minute);
  TEST_ASSERT_EQUAL(SetResult::kInvalid, config::setField(c, "rb_mode", "hourly"));
  TEST_ASSERT_EQUAL(SetResult::kInvalid, config::setField(c, "rb_day", "7"));
  TEST_ASSERT_EQUAL(SetResult::kInvalid, config::setField(c, "rb_day", "-1"));
  TEST_ASSERT_EQUAL(SetResult::kInvalid, config::setField(c, "rb_time", "24:00"));
  TEST_ASSERT_EQUAL(SetResult::kInvalid, config::setField(c, "rb_time", "3pm"));
  TEST_ASSERT_EQUAL(6, c.reboot.weekday);  // failed sets change nothing
  TEST_ASSERT_EQUAL(3, c.reboot.hour);
  // Reboot settings apply live: no restart for them.
  AppConfig d = c;
  d.reboot.mode = RebootMode::kDaily;
  TEST_ASSERT_FALSE(config::requiresRestart(c, d));
}

static void test_reboot_settings_survive_nvs_round_trip() {
  MemKvStore kv;
  AppConfig c;
  config::setField(c, "rb_mode", "daily");
  config::setField(c, "rb_time", "23:05");
  config::setField(c, "rb_day", "2");
  TEST_ASSERT_TRUE(config::save(kv, c));
  AppConfig back;
  TEST_ASSERT_TRUE(config::load(kv, back));
  TEST_ASSERT_TRUE(back.reboot == c.reboot);
  // Settings saved by older firmware (no rb_* keys) load with the schedule off.
  MemKvStore old;
  old.setU32("cfg_ver", 1);
  old.setString("up_pri", "quad9");
  old.setString("up_sec", "cloudflare");
  AppConfig fromOld;
  TEST_ASSERT_TRUE(config::load(old, fromOld));
  TEST_ASSERT_EQUAL(static_cast<int>(RebootMode::kOff), static_cast<int>(fromOld.reboot.mode));
}

static void test_static_ip_is_neither_exported_nor_restored() {
  AppConfig source, target;
  const char* fields[][2] = {{"ip_mode", "static"},
                             {"ip_addr", "192.168.1.50"},
                             {"ip_mask", "255.255.255.0"},
                             {"ip_gw", "192.168.1.1"}};
  for (const auto& f : fields) TEST_ASSERT_EQUAL(SetResult::kOk, config::setField(source, f[0], f[1]));
  for (size_t i = 0; i < config::kKeyCount; i++)
    TEST_ASSERT_NOT_EQUAL(0, strncmp(config::kKeys[i], "ip_", 3));
  Backup imported;
  TEST_ASSERT_TRUE(
      parse(wrap("\"settings\":{\"ip_mode\":\"static\",\"ip_addr\":\"192.168.1.9\",\"blk_ttl\":42}"),
            imported, nullptr, 0, source));
  TEST_ASSERT_TRUE(imported.settings.ip.enabled);  // the board keeps its own
  TEST_ASSERT_EQUAL_STRING("192.168.1.50", imported.settings.ip.address);
  TEST_ASSERT_TRUE(parse(wrap("\"settings\":{\"ip_mode\":\"static\"}"), imported, nullptr, 0, target));
  TEST_ASSERT_FALSE(imported.settings.ip.enabled);
}

static void test_hostname_is_not_restored_from_backup() {
  AppConfig source, target;
  TEST_ASSERT_EQUAL(SetResult::kOk, config::setField(source, "hostname", "blocker-one"));
  TEST_ASSERT_EQUAL(SetResult::kOk, config::setField(target, "hostname", "blocker-two"));
  Backup exported;
  exported.settings = source;
  config::BackupMeta meta;
  meta.hostname = source.hostname;
  const std::string json = write(exported, meta);
  TEST_ASSERT_TRUE(json.find("blocker-one") != std::string::npos);
  Backup imported;
  TEST_ASSERT_TRUE(parse(json, imported, nullptr, 0, target));
  TEST_ASSERT_EQUAL_STRING("blocker-two", imported.settings.hostname);
  TEST_ASSERT_TRUE(
      parse(wrap("\"settings\":{\"hostname\":\"wrong\",\"blk_ttl\":42}"), imported, nullptr, 0, target));
  TEST_ASSERT_EQUAL_STRING("blocker-two", imported.settings.hostname);
  TEST_ASSERT_EQUAL_UINT32(42, imported.settings.blockedTtl);
}

static void test_cpu_speed_backup() {
  Backup exported, imported;
  exported.settings.cpuMhz = 160;
  config::BackupMeta meta;
  const std::string json = write(exported, meta);
  TEST_ASSERT_TRUE(json.find("\"cpu_mhz\": 160") != std::string::npos);
  TEST_ASSERT_TRUE(parse(json, imported));
  TEST_ASSERT_EQUAL(160, imported.settings.cpuMhz);
  TEST_ASSERT_FALSE(parse(wrap("\"settings\":{\"cpu_mhz\":120}"), imported));
  TEST_ASSERT_TRUE(parse(wrap("\"settings\":{\"blk_ttl\":42}"), imported, nullptr, 0, exported.settings));
  TEST_ASSERT_EQUAL(160, imported.settings.cpuMhz);
}

static void test_every_key_is_settable() {
  for (size_t i = 0; i < config::kKeyCount; i++) {
    AppConfig c;
    TEST_ASSERT_NOT_EQUAL_MESSAGE(static_cast<int>(SetResult::kUnknownKey),
                                  static_cast<int>(config::setField(c, config::kKeys[i], "")),
                                  config::kKeys[i]);
  }
}

static void test_a_file_without_the_help_page_leaves_the_setting() {
  AppConfig on;
  on.helpPage = true;
  Backup out;
  TEST_ASSERT_TRUE(parse(wrap("\"settings\":{\"blk_ttl\":42}"), out, nullptr, 0, on));
  TEST_ASSERT_TRUE(out.settings.helpPage);
  TEST_ASSERT_TRUE(parse(wrap("\"settings\":{\"blk_ttl\":42}"), out));
  TEST_ASSERT_FALSE(out.settings.helpPage);
}

// ---- rule domains ---------------------------------------------------------------

static void test_rule_domain_normalisation() {
  char out[rules::kMaxRuleDomain + 1];
  struct Case {
    const char* in;
    const char* want;  // nullptr = rejected
  } cases[] = {
      {"Ads.Example.COM", "ads.example.com"},
      {"  *.tracker.net.  ", "tracker.net"},
      {"..*.x.io", "x.io"},
      {"_dmarc.example.org", "_dmarc.example.org"},
      {"localhost", nullptr},
      {"a.b", "a.b"},
      {"ab", nullptr},
      {"a..b.com", nullptr},
      {"bad domain.com", nullptr},
      {"ex@mple.com", nullptr},
      {"*.", nullptr},
      {"", nullptr},
      {"\xC3\xA9.com", nullptr},  // IDN must be given as punycode
  };
  for (const Case& c : cases) {
    const bool ok = rules::normaliseRuleDomain(c.in, strlen(c.in), out, sizeof(out));
    TEST_ASSERT_EQUAL_MESSAGE(c.want != nullptr, ok, c.in);
    if (c.want) TEST_ASSERT_EQUAL_STRING(c.want, out);
  }
  std::string longest = std::string(249, 'a') + ".com";  // 253
  TEST_ASSERT_TRUE(rules::normaliseRuleDomain(longest.c_str(), longest.size(), out, sizeof(out)));
  longest = "a" + longest;
  TEST_ASSERT_FALSE(rules::normaliseRuleDomain(longest.c_str(), longest.size(), out, sizeof(out)));
  TEST_ASSERT_FALSE(rules::normaliseRuleDomain("a.com", 5, out, 10));  // buffer too small
}

// ---- export / import ------------------------------------------------------------

static clients::DeviceKey at(uint32_t address, uint8_t mac = 0) {  // mac: its last byte, 0 = unknown
  clients::DeviceKey k;
  k.ip = address;
  if ((k.hasMac = mac != 0)) k.mac[5] = mac;
  return k;
}

static Backup sample() {
  Backup b;
  config::setField(b.settings, "up_pri", "quad9");
  config::setField(b.settings, "up_sec", "custom");
  config::setField(b.settings, "up_cip", "94.140.14.14");
  config::setField(b.settings, "up_cname", "dns.adguard-dns.com");
  config::setField(b.settings, "pad", "0");
  config::setField(b.settings, "blk_ttl", "300");
  config::setField(b.settings, "tz", "CET-1CEST,M3.5.0,M10.5.0/3");
  config::setField(b.settings, "log", "3");
  config::setField(b.settings, "help", "1");
  config::setField(b.settings, "btn_pause", "1");
  config::setField(b.settings, "led", "always");
  config::setField(b.settings, "led_pin", "38");
  config::setField(b.settings, "cname", "0");
  config::setField(b.settings, "rebind", "1");
  config::setField(b.settings, "find_names", "0");
  config::setField(b.settings, "stale", "0");
  config::setField(b.settings, "rb_mode", "weekly");
  config::setField(b.settings, "rb_day", "0");
  config::setField(b.settings, "rb_time", "04:30");
  b.blocklistUrl = "https://example.com/list.bin";
  b.blocklistHour = 3;
  b.blocklistMinute = 15;
  b.blockRules = ruleList({"ads.example.com", "tracker.net"});
  b.allowRules = ruleList({"cdn.example.com"});
  b.bans = clients::makeDeviceList(HeapMemory::get());
  b.bans->addBan(at(ip(192, 168, 1, 50)));
  b.bans->addBan(at(ip(10, 0, 0, 7)));
  return b;
}

static void test_export_import_round_trip() {
  const Backup in = sample();
  config::BackupMeta meta;
  meta.firmware = "0.4.0";
  meta.hostname = "s3adblock";
  meta.exported = "2026-11-07 14:02";
  const std::string text = write(in, meta);
  TEST_ASSERT_NOT_NULL(strstr(text.c_str(), "\"format\": \"esp32-s3-adblock-settings\""));
  TEST_ASSERT_NOT_NULL(strstr(text.c_str(), "\"pad\": false"));
  TEST_ASSERT_NOT_NULL(strstr(text.c_str(), "\"blk_ttl\": 300"));
  TEST_ASSERT_NOT_NULL(strstr(text.c_str(), "\"help\": true"));
  TEST_ASSERT_NOT_NULL(strstr(text.c_str(), "\"btn_pause\": true"));
  TEST_ASSERT_NOT_NULL(strstr(text.c_str(), "\"led\": \"always\""));
  TEST_ASSERT_NOT_NULL(strstr(text.c_str(), "\"led_pin\": 38"));
  TEST_ASSERT_NOT_NULL(strstr(text.c_str(), "\"cname\": false"));
  TEST_ASSERT_NOT_NULL(strstr(text.c_str(), "\"rebind\": true"));
  TEST_ASSERT_NOT_NULL(strstr(text.c_str(), "\"find_names\": false"));
  TEST_ASSERT_NOT_NULL(strstr(text.c_str(), "\"stale\": false"));
  TEST_ASSERT_NOT_NULL(strstr(write(Backup{}, meta).c_str(), "\"stale\": true"));  // at its default too
  TEST_ASSERT_NOT_NULL(strstr(text.c_str(), "\"192.168.1.50\""));
  TEST_ASSERT_NULL(strstr(text.c_str(), "pass"));  // never any password field
  for (size_t i = 0; i < config::kKeyCount; i++) {
    const std::string key = std::string("\"") + config::kKeys[i] + "\":";
    TEST_ASSERT_NOT_NULL_MESSAGE(strstr(text.c_str(), key.c_str()), config::kKeys[i]);
  }

  Backup out;
  char why[160] = "";
  TEST_ASSERT_TRUE_MESSAGE(parse(text, out, why, sizeof(why)), why);
  TEST_ASSERT_TRUE(out.hasSettings && out.hasBlocklistUrl && out.hasBlocklistTime && out.hasBlockRules &&
                   out.hasAllowRules && out.hasBans);
  TEST_ASSERT_EQUAL(0u, out.ignoredKeys);
  TEST_ASSERT_FALSE(config::requiresRestart(in.settings, out.settings));
  TEST_ASSERT_TRUE(in.settings.reboot == out.settings.reboot);
  TEST_ASSERT_EQUAL_STRING(in.settings.timezone, out.settings.timezone);
  TEST_ASSERT_EQUAL(in.settings.logLevel, out.settings.logLevel);
  TEST_ASSERT_TRUE(out.settings.helpPage);
  TEST_ASSERT_TRUE(out.settings.buttonPause);
  TEST_ASSERT_FALSE(out.settings.serveStale);
  TEST_ASSERT_TRUE(out.settings.light == diag::LightMode::kAlways);
  TEST_ASSERT_EQUAL(38, out.settings.lightPin);
  TEST_ASSERT_EQUAL_STRING(in.blocklistUrl.c_str(), out.blocklistUrl.c_str());
  TEST_ASSERT_EQUAL(3, out.blocklistHour);
  TEST_ASSERT_EQUAL(15, out.blocklistMinute);
  TEST_ASSERT_EQUAL_STRING(textOf(in.blockRules).c_str(), textOf(out.blockRules).c_str());
  TEST_ASSERT_EQUAL(2u, countOf(out.blockRules));
  TEST_ASSERT_EQUAL_STRING(textOf(in.allowRules).c_str(), textOf(out.allowRules).c_str());
  TEST_ASSERT_EQUAL(2, out.bans->bans());
  TEST_ASSERT_TRUE(out.bans->banned(at(ip(192, 168, 1, 50))));
  TEST_ASSERT_TRUE(out.bans->banned(at(ip(10, 0, 0, 7))));

  // Exporting the import gives the same file.
  const std::string again = write(out, meta);
  TEST_ASSERT_EQUAL_STRING(text.c_str(), again.c_str());
}

static void test_export_of_defaults_and_empty_lists_round_trips() {
  Backup empty;
  const std::string text = write(empty);
  Backup out;
  char why[160] = "";
  TEST_ASSERT_TRUE_MESSAGE(parse(text, out, why, sizeof(why)), why);
  TEST_ASSERT_TRUE(out.hasBlockRules);
  TEST_ASSERT_EQUAL(0u, countOf(out.blockRules));
  TEST_ASSERT_EQUAL(0, out.bans->bans());
  TEST_ASSERT_EQUAL_STRING("", out.blocklistUrl.c_str());  // "" = built-in default list
}

static void test_blocklist_url_in_effect() {
  // Decides whether a form sends a different address, before anything is saved.
  const char* def = "https://example.github.io/repo/blocklist.bin";
  const char* own = "https://example.com/list.bin";
  const auto inEffect = [&](const char* u) { return config::blocklistUrlInEffect(u, strlen(u), def); };
  TEST_ASSERT_EQUAL_STRING(def, inEffect(""));
  TEST_ASSERT_EQUAL_STRING(def, inEffect(def));
  TEST_ASSERT_EQUAL_STRING(def, inEffect(config::kLegacyBlocklistUrl));
  TEST_ASSERT_EQUAL_STRING(own, inEffect(own));
}

static void test_default_blocklist_urls() {
  const char* def = "https://example.github.io/repo/blocklist.bin";
  const auto isDefault = [&](const char* u) { return config::isDefaultBlocklistUrl(u, strlen(u), def); };
  TEST_ASSERT_TRUE(isDefault(""));
  TEST_ASSERT_TRUE(isDefault(def));
  TEST_ASSERT_TRUE(isDefault(config::kLegacyBlocklistUrl));  // the immutable release: stale forever
  // Boards have exactly this in NVS.
  TEST_ASSERT_EQUAL_STRING(
      "https://github.com/denzilrdz/esp32-s3-adblock/releases/download/blocklist/blocklist.bin",
      config::kLegacyBlocklistUrl);
  TEST_ASSERT_FALSE(config::isDefaultBlocklistUrl(def, strlen(def), nullptr));
  TEST_ASSERT_TRUE(config::isDefaultBlocklistUrl(config::kLegacyBlocklistUrl,
                                                 strlen(config::kLegacyBlocklistUrl), nullptr));
  // Exact matches only: a custom list on the same host, a prefix or a longer URL stays custom.
  TEST_ASSERT_FALSE(isDefault("https://example.com/list.bin"));
  TEST_ASSERT_FALSE(isDefault("https://example.github.io/repo/blocklist.bin.old"));
  TEST_ASSERT_FALSE(isDefault("https://example.github.io/repo/"));
  TEST_ASSERT_FALSE(
      isDefault("https://github.com/denzilrdz/esp32-s3-adblock/releases/download/blocklist/other.bin"));
  TEST_ASSERT_FALSE(config::isDefaultBlocklistUrl(def, strlen(def) - 1, def));
  TEST_ASSERT_TRUE(
      config::validBlocklistUrl(config::kLegacyBlocklistUrl, strlen(config::kLegacyBlocklistUrl), nullptr));
}

static const config::BlocklistUrlKeys kUrlKeys{"bl_url", "bl_etag"};
static const char* const kDefaultUrl = "https://example.github.io/repo/blocklist.bin";

static void test_blocklist_url_on_boot() {
  char buf[config::kMaxBlocklistUrl + 1];
  {  // nothing stored: the default, nothing written
    MemKvStore kv;
    kv.setString("bl_etag", "\"e1\"");
    const size_t writes = kv.writes;
    TEST_ASSERT_FALSE(config::loadBlocklistUrl(kv, kUrlKeys, kDefaultUrl, buf, sizeof(buf)));
    TEST_ASSERT_EQUAL_STRING(kDefaultUrl, buf);
    TEST_ASSERT_EQUAL(writes, kv.writes);
    TEST_ASSERT_TRUE(kv.getString("bl_etag", buf, sizeof(buf)));  // its ETag stays
  }
  {  // a custom URL is kept with its ETag
    MemKvStore kv;
    kv.setString("bl_url", "https://example.com/list.bin");
    kv.setString("bl_etag", "\"e1\"");
    TEST_ASSERT_FALSE(config::loadBlocklistUrl(kv, kUrlKeys, kDefaultUrl, buf, sizeof(buf)));
    TEST_ASSERT_EQUAL_STRING("https://example.com/list.bin", buf);
    TEST_ASSERT_TRUE(kv.getString("bl_url", buf, sizeof(buf)));
    TEST_ASSERT_TRUE(kv.getString("bl_etag", buf, sizeof(buf)));
  }
  {  // the frozen release URL: moved to the default, its key and ETag erased
    MemKvStore kv;
    kv.setString("bl_url", config::kLegacyBlocklistUrl);
    kv.setString("bl_etag", "\"e1\"");
    TEST_ASSERT_TRUE(config::loadBlocklistUrl(kv, kUrlKeys, kDefaultUrl, buf, sizeof(buf)));
    TEST_ASSERT_EQUAL_STRING(kDefaultUrl, buf);
    TEST_ASSERT_FALSE(kv.getString("bl_url", buf, sizeof(buf)));
    TEST_ASSERT_FALSE(kv.getString("bl_etag", buf, sizeof(buf)));
  }
  {  // the current default's text: key erased (follow later moves), ETag kept
    MemKvStore kv;
    kv.setString("bl_url", kDefaultUrl);
    kv.setString("bl_etag", "\"e1\"");
    TEST_ASSERT_FALSE(config::loadBlocklistUrl(kv, kUrlKeys, kDefaultUrl, buf, sizeof(buf)));
    TEST_ASSERT_EQUAL_STRING(kDefaultUrl, buf);
    TEST_ASSERT_FALSE(kv.getString("bl_url", buf, sizeof(buf)));
    TEST_ASSERT_TRUE(kv.getString("bl_etag", buf, sizeof(buf)));
  }
}

static void test_blocklist_url_save() {
  char buf[config::kMaxBlocklistUrl + 1];
  MemKvStore kv;
  // A custom URL is stored; switching to it drops the default list's ETag.
  kv.setString("bl_etag", "\"e1\"");
  const char* custom = "https://example.com/list.bin";
  TEST_ASSERT_EQUAL_STRING(
      custom, config::saveBlocklistUrl(kv, kUrlKeys, kDefaultUrl, custom, strlen(custom), kDefaultUrl));
  TEST_ASSERT_TRUE(kv.getString("bl_url", buf, sizeof(buf)));
  TEST_ASSERT_EQUAL_STRING(custom, buf);
  TEST_ASSERT_FALSE(kv.getString("bl_etag", buf, sizeof(buf)));
  // Saving the same URL again keeps its ETag.
  kv.setString("bl_etag", "\"e2\"");
  config::saveBlocklistUrl(kv, kUrlKeys, kDefaultUrl, custom, strlen(custom), custom);
  TEST_ASSERT_TRUE(kv.getString("bl_etag", buf, sizeof(buf)));
  // "", the default's text and the legacy URL all mean the default: nothing stored.
  for (const char* u : {"", kDefaultUrl, config::kLegacyBlocklistUrl}) {
    kv.setString("bl_url", custom);
    kv.setString("bl_etag", "\"e3\"");
    TEST_ASSERT_EQUAL_STRING(kDefaultUrl,
                             config::saveBlocklistUrl(kv, kUrlKeys, kDefaultUrl, u, strlen(u), custom));
    TEST_ASSERT_FALSE_MESSAGE(kv.getString("bl_url", buf, sizeof(buf)), u);
    TEST_ASSERT_FALSE_MESSAGE(kv.getString("bl_etag", buf, sizeof(buf)), u);  // URL changed
  }
  // Already on the default: saving it again keeps the ETag.
  kv.setString("bl_etag", "\"e4\"");
  config::saveBlocklistUrl(kv, kUrlKeys, kDefaultUrl, "", 0, kDefaultUrl);
  TEST_ASSERT_TRUE(kv.getString("bl_etag", buf, sizeof(buf)));
}

static void test_blocklist_url_save_failure_changes_nothing() {
  char buf[config::kMaxBlocklistUrl + 1];
  const char* mine = "https://example.com/list.bin";
  const char* next = "https://example.com/next.bin";
  for (const char* u : {next, ""}) {  // a write, and the default's erase
    MemKvStore kv;
    kv.setString("bl_url", mine);
    kv.setString("bl_etag", "\"e1\"");
    kv.failWrites = true;
    TEST_ASSERT_NULL(config::saveBlocklistUrl(kv, kUrlKeys, kDefaultUrl, u, strlen(u), mine));
    TEST_ASSERT_TRUE(kv.getString("bl_url", buf, sizeof(buf)));
    TEST_ASSERT_EQUAL_STRING(mine, buf);
    TEST_ASSERT_TRUE(kv.getString("bl_etag", buf, sizeof(buf)));
  }
}

static void test_back_to_the_default_list_survives_a_restart() {
  // "Saved", and after the next restart the old address was back: NVS forgets a key before it
  // erases it, so a failed erase reads as "nothing stored" until then.
  const char* mine = "https://example.com/list.bin";
  for (size_t works = 0; works <= 3; works++) {
    char buf[config::kMaxBlocklistUrl + 1];
    MemKvStore kv;
    kv.hideFailedErase = true;
    kv.setString("bl_url", mine);
    kv.setString("bl_etag", "\"e1\"");
    kv.failAfter = kv.writes + works;
    const bool saved = config::saveBlocklistUrl(kv, kUrlKeys, kDefaultUrl, "", 0, mine) != nullptr;
    TEST_ASSERT_EQUAL(works >= 1, saved);
    kv.restart();
    kv.failAfter = SIZE_MAX;
    config::loadBlocklistUrl(kv, kUrlKeys, kDefaultUrl, buf, sizeof(buf));
    TEST_ASSERT_EQUAL_STRING(saved ? kDefaultUrl : mine, buf);
    if (!saved) TEST_ASSERT_TRUE(kv.getString("bl_etag", buf, sizeof(buf)));
    // Saved: an ETag that stays is harmless, the updater sends it only to the URL it came from.
  }
}

static void test_blocklist_time_is_saved_whole_or_not_at_all() {
  for (size_t works = 0; works <= 2; works++) {
    MemKvStore kv;
    kv.setU32("bl_hour", 2);
    kv.setU32("bl_min", 0);
    kv.failAfter = kv.writes + works;
    const bool saved = config::saveBlocklistTime(kv, "bl_hour", "bl_min", 4, 30, 2);
    TEST_ASSERT_EQUAL(works == 2, saved);
    uint32_t h = 99, m = 99;
    kv.getU32("bl_hour", h);
    kv.getU32("bl_min", m);
    TEST_ASSERT_EQUAL(saved ? 30 : 0, m);
    if (works != 1) TEST_ASSERT_EQUAL(saved ? 4 : 2, h);
  }
  // Only the second write fails: the hour goes back.
  struct MinuteFails final : hal::IKeyValueStore {
    MemKvStore kv;
    bool getString(const char* k, char* o, size_t n) const override { return kv.getString(k, o, n); }
    bool setString(const char* k, const char* v) override { return kv.setString(k, v); }
    bool getU32(const char* k, uint32_t& o) const override { return kv.getU32(k, o); }
    bool setU32(const char* k, uint32_t v) override { return strcmp(k, "bl_min") != 0 && kv.setU32(k, v); }
    bool getBool(const char* k, bool& o) const override { return kv.getBool(k, o); }
    bool setBool(const char* k, bool v) override { return kv.setBool(k, v); }
    bool getI64(const char* k, int64_t& o) const override { return kv.getI64(k, o); }
    bool setI64(const char* k, int64_t v) override { return kv.setI64(k, v); }
    bool getBlob(const char* k, uint8_t* o, size_t n, size_t& l) const override {
      return kv.getBlob(k, o, n, l);
    }
    bool setBlob(const char* k, const uint8_t* d, size_t n) override { return kv.setBlob(k, d, n); }
    bool erase(const char* k) override { return kv.erase(k); }
  } kv;
  TEST_ASSERT_FALSE(config::saveBlocklistTime(kv, "bl_hour", "bl_min", 4, 30, 2));
  uint32_t h = 99;
  TEST_ASSERT_TRUE(kv.getU32("bl_hour", h));
  TEST_ASSERT_EQUAL(2, h);
}

static void test_missing_sections_leave_the_device_unchanged() {
  AppConfig current;
  config::setField(current, "up_pri", "quad9");
  config::setField(current, "up_sec", "cloudflare");
  Backup b;
  char why[160] = "";
  TEST_ASSERT_TRUE_MESSAGE(parse(wrap("\"settings\":{\"log\":0}"), b, why, sizeof(why), current), why);
  TEST_ASSERT_TRUE(b.hasSettings);
  TEST_ASSERT_FALSE(b.hasBlocklistUrl || b.hasBlocklistTime || b.hasBlockRules || b.hasAllowRules ||
                    b.hasBans);
  TEST_ASSERT_EQUAL(0, b.settings.logLevel);
  TEST_ASSERT_EQUAL(static_cast<int>(config::Provider::kQuad9), static_cast<int>(b.settings.primary));
  TEST_ASSERT_TRUE(parse(wrap(""), b));  // nothing at all: valid, changes nothing
  TEST_ASSERT_FALSE(b.hasSettings);
  TEST_ASSERT_TRUE(parse(wrap("\"rules\":{\"allow\":[\"a.com\"]}"), b));
  TEST_ASSERT_TRUE(b.hasAllowRules);
  TEST_ASSERT_FALSE(b.hasBlockRules);  // only the list that is present is replaced
}

static void test_settings_values_accept_text_too() {
  Backup b;
  char why[160] = "";
  TEST_ASSERT_TRUE_MESSAGE(
      parse(wrap("\"settings\":{\"pad\":\"off\",\"blk_ttl\":\" 60 \",\"rb_day\":\"3\",\"ad\":\"true\"}"), b,
            why, sizeof(why)),
      why);
  TEST_ASSERT_FALSE(b.settings.padding);
  TEST_ASSERT_EQUAL(60u, b.settings.blockedTtl);
  TEST_ASSERT_EQUAL(3, b.settings.reboot.weekday);
}

static void test_rules_are_normalised_and_deduplicated() {
  Backup b;
  char why[160] = "";
  TEST_ASSERT_TRUE_MESSAGE(
      parse(wrap("\"rules\":{\"block\":[\"Ads.Example.com\",\"*.ads.example.com\",\"x.io.\",\"x.io\"]}"), b,
            why, sizeof(why)),
      why);
  TEST_ASSERT_EQUAL_STRING("ads.example.com\nx.io\n", textOf(b.blockRules).c_str());
  TEST_ASSERT_EQUAL(2u, countOf(b.blockRules));
}

static void test_patterns_have_keys_of_their_own() {
  Backup b;
  b.blockRules = ruleList({"a.example", "ads*", "b.example", "*.xyz"});
  b.allowRules = ruleList({"*good*"});
  const std::string text = write(b);
  // 1.0.0 refuses the file for one rule with "*" in these two.
  Backup in;
  TEST_ASSERT_TRUE(parse(text, in));
  TEST_ASSERT_EQUAL(0, in.ignoredKeys);
  TEST_ASSERT_EQUAL_STRING("a.example\nb.example\nads*\n*.xyz\n", textOf(in.blockRules).c_str());
  TEST_ASSERT_EQUAL_STRING("*good*\n", textOf(in.allowRules).c_str());
  TEST_ASSERT_EQUAL(2, in.blockRules->patterns());
  // Without patterns no key that 1.0.0 doesn't know: as a second blocker it would take no copy.
  b.allowRules = ruleList({"good.example"});
  TEST_ASSERT_EQUAL(std::string::npos, write(b).find("allowPatterns"));
  b.blockRules = ruleList({"a.example"});
  TEST_ASSERT_EQUAL(std::string::npos, write(b).find("Patterns"));
  expectError(wrap("\"rules\":{\"block\":[\"ads*\"]}"), "invalid domain \"ads*\"");
  expectError(wrap("\"rules\":{\"block\":[],\"blockPatterns\":[\"a.example\"]}"), "invalid pattern");
  expectError(wrap("\"rules\":{\"block\":[],\"blockPatterns\":[\"*\"]}"), "invalid pattern");
  expectError(wrap("\"rules\":{\"blockPatterns\":[\"ads*\"]}"), "rules.blockPatterns needs rules.block");
  // In any order, twice the same, and none at all, as from 1.0.0.
  TEST_ASSERT_TRUE(parse(
      wrap("\"rules\":{\"allowPatterns\":[\"AD*\",\"ad**\"],\"blockPatterns\":[],\"allow\":[\"a.example\"]}"),
      in));
  TEST_ASSERT_EQUAL_STRING("a.example\nad*\n", textOf(in.allowRules).c_str());
  TEST_ASSERT_FALSE(in.hasBlockRules);
  TEST_ASSERT_TRUE(parse(wrap("\"rules\":{\"block\":[\"a.example\"]}"), in));
  TEST_ASSERT_EQUAL_STRING("a.example\n", textOf(in.blockRules).c_str());
  std::string many;
  for (size_t i = 0; i <= rules::kMaxPatterns; i++)
    many += (i ? ",\"ad" : "\"ad") + std::to_string(i) + "*\"";
  expectError(wrap("\"rules\":{\"block\":[],\"blockPatterns\":[" + many + "]}"), "more than 32 patterns");
}

static void test_rule_and_ban_limits() {
  std::string list;
  for (size_t i = 0; i < config::kMaxBackupRules; i++) {
    if (i) list += ',';
    list += "\"d" + std::to_string(i) + ".example.com\"";
  }
  Backup b;
  char why[160] = "";
  TEST_ASSERT_TRUE_MESSAGE(parse(wrap("\"rules\":{\"block\":[" + list + "]}"), b, why, sizeof(why)), why);
  TEST_ASSERT_EQUAL(config::kMaxBackupRules, countOf(b.blockRules));
  expectError(wrap("\"rules\":{\"block\":[" + list + ",\"one-more.com\"]}"), "more than 1000");

  std::string bans;
  for (int i = 0; i < static_cast<int>(clients::DeviceList::kMaxBans); i++)
    bans += (i ? "," : "") + std::string("\"10.0.0.") + std::to_string(i + 1) + "\"";
  TEST_ASSERT_TRUE(parse(wrap("\"bans\":[" + bans + "]"), b));
  TEST_ASSERT_EQUAL(clients::DeviceList::kMaxBans, b.bans->bans());
  TEST_ASSERT_TRUE(parse(wrap("\"bans\":[" + bans + ",\"10.0.0.1\"]"), b));  // duplicate: no extra slot
  expectError(wrap("\"bans\":[" + bans + ",\"10.0.1.1\"]"), "more than 32");
}

static void test_rejects_wrong_files_with_a_reason() {
  expectError("", "not a settings file");
  expectError("[]", "not a settings file");
  expectError("{\"version\":1}", "no \"format\"");
  expectError("{\"format\":\"other-app\",\"version\":1}", "not a settings file");
  expectError("{\"format\":7,\"version\":1}", "not a settings file");
  expectError("{\"format\":\"esp32-s3-adblock-settings\"}", "no \"version\"");
  expectError("{\"format\":\"esp32-s3-adblock-settings\",\"version\":2}", "needs newer firmware");
  expectError("{\"format\":\"esp32-s3-adblock-settings\",\"version\":0}", "version 0");
  expectError("{\"format\":\"esp32-s3-adblock-settings\",\"version\":1", "unexpected end");
  expectError(wrap("") + "x", "unexpected data");
  expectError("\xEF\xBB\xBF", "not a settings file");
  // A BOM before a valid file is fine.
  Backup b;
  TEST_ASSERT_TRUE(parse("\xEF\xBB\xBF" + wrap(""), b));
}

static void test_rejects_invalid_values_with_the_field_name() {
  expectError(wrap("\"settings\":{\"up_cip\":\"300.1.1.1\"}"), "settings.up_cip");
  expectError(wrap("\"settings\":{\"blk_ttl\":99999}"), "settings.blk_ttl");
  expectError(wrap("\"settings\":{\"blk_ttl\":-1}"), "settings");
  expectError(wrap("\"settings\":{\"blk_ttl\":1.5}"), "settings");
  expectError(wrap("\"settings\":{\"pad\":1}"), "settings.pad: wrong type");
  expectError(wrap("\"settings\":{\"tz\":true}"), "settings.tz: wrong type");
  expectError(wrap("\"settings\":{\"tz\":null}"), "settings.tz: wrong type");
  expectError(wrap("\"settings\":{\"tz\":\"UTC;reboot\"}"), "settings.tz");
  expectError(wrap("\"settings\":{\"rb_mode\":\"hourly\"}"), "settings.rb_mode");
  expectError(wrap("\"settings\":{\"rb_time\":\"25:00\"}"), "settings.rb_time");
  expectError(wrap("\"settings\":{\"up_pri\":\"none\"}"), "Choose a main DNS provider.");
  expectError(wrap("\"settings\":{\"up_pri\":\"custom\"}"), "Your own DNS provider needs");
  expectError(wrap("\"settings\":[]"), "settings");
  expectError(wrap("\"settings\":{\"log\":}"), "settings: unexpected character");
  expectError(wrap("\"settings\":{\"tz\":\"" + std::string(200, 'A') + "\"}"), "too long");
  expectError(wrap("\"blocklist\":{\"url\":\"http://plain.example/list.bin\"}"), "https://");
  expectError(wrap("\"blocklist\":{\"url\":\"https://a b/\"}"), "spaces");
  expectError(wrap("\"blocklist\":{\"url\":\"https://" + std::string(200, 'a') + "\"}"), "too long");
  expectError(wrap("\"blocklist\":{\"time\":\"2am\"}"), "HH:MM");
  expectError(wrap("\"blocklist\":{\"time\":200}"), "HH:MM");
  expectError(wrap("\"rules\":{\"block\":[\"not a domain\"]}"), "rules.block: invalid domain");
  expectError(wrap("\"rules\":{\"allow\":[42]}"), "rules.allow");
  expectError(wrap("\"rules\":{\"allow\":\"a.com\"}"), "rules.allow");
  expectError(wrap("\"bans\":[\"192.168.1.256\"]"), "bans: invalid IPv4");
  expectError(wrap("\"bans\":[\"fd00::1\"]"), "bans: invalid IPv4");
  expectError(wrap("\"bans\":[7]"), "bans: invalid IPv4");
  expectError(wrap("\"bans\":[\"10.0.0.1\",]"), "bans");
}

// A bad file changes nothing: the output is reset, not half-filled.
static void test_failed_parse_leaves_an_empty_result() {
  Backup b = sample();
  b.hasSettings = true;
  TEST_ASSERT_FALSE(parse(wrap("\"rules\":{\"block\":[\"ok.com\"]},\"bans\":[\"bad\"]"), b));
  TEST_ASSERT_FALSE(b.hasSettings || b.hasBlockRules || b.hasBans);
  TEST_ASSERT_EQUAL(0u, countOf(b.blockRules));
}

// The dashboard reads the file with JSON.parse, where the last one of two wins, and names the list
// address before it sends the file. Both must see the same file.
static void test_a_key_that_is_there_twice_is_refused() {
  const std::string url = "\"blocklist\":{\"url\":\"https://a.example/l.bin\"}";
  const std::string time = "\"blocklist\":{\"time\":\"02:00\"}";
  const char* const twice = "\"blocklist\" is in the file twice";
  expectError(wrap(url + "," + time), twice);
  expectError(wrap(time + "," + url), twice);
  expectError(wrap(url + ",\"future\":1," + url), twice);
  const char* const sections[][2] = {{"settings", "{}"}, {"blocklist", "{}"}, {"rules", "{}"},
                                     {"bans", "[]"},     {"bansByMac", "[]"}, {"devices", "[]"},
                                     {"rewrites", "[]"}, {"profiles", "[]"},  {"firmware", "\"1\""},
                                     {"hostname", "1"},  {"exported", "1"}};
  for (const auto& s : sections) {
    const std::string one = std::string("\"") + s[0] + "\":" + s[1];
    Backup b;
    TEST_ASSERT_TRUE_MESSAGE(parse(wrap(one), b), s[0]);
    expectError(wrap(one + "," + one), (std::string("\"") + s[0] + "\" is in the file twice").c_str());
  }
  expectError(wrap("\"format\":\"esp32-s3-adblock-settings\""), "\"format\" is in the file twice");
  expectError(wrap("\"version\":1"), "\"version\" is in the file twice");
  expectError(wrap("\"blocklist\":{\"url\":\"https://a.example/l.bin\",\"url\":\"\"}"),
              "\"blocklist.url\" is in the file twice");
  expectError(wrap("\"blocklist\":{\"time\":\"02:00\",\"url\":\"\",\"time\":\"02:00\"}"),
              "\"blocklist.time\" is in the file twice");
  Backup b;  // keys that nobody reads
  TEST_ASSERT_TRUE(
      parse(wrap("\"url\":1,\"url\":2,\"future\":1,\"future\":2,\"blocklist\":{\"etag\":1,\"etag\":2}"), b));
  TEST_ASSERT_EQUAL(6, b.ignoredKeys);
}

static void test_half_a_blocklist_section_leaves_the_other_half() {
  Backup b;
  TEST_ASSERT_TRUE(parse(wrap("\"blocklist\":{\"time\":\"04:30\"}"), b));
  TEST_ASSERT_TRUE(b.hasBlocklistTime && !b.hasBlocklistUrl);  // "" would mean the default list
  TEST_ASSERT_TRUE(parse(wrap("\"blocklist\":{\"url\":\"\"}"), b));
  TEST_ASSERT_TRUE(b.hasBlocklistUrl && !b.hasBlocklistTime);
  TEST_ASSERT_TRUE(parse(wrap("\"blocklist\":{}"), b));
  TEST_ASSERT_FALSE(b.hasBlocklistUrl || b.hasBlocklistTime);
}

static void test_keys_mean_the_same_as_in_the_browser() {
  Backup b;
  // Escapes are decoded first, for the check for two of them as well.
  TEST_ASSERT_TRUE(
      parse(wrap("\"block\\u006cist\":{\"\\u0075rl\":\"https://a.example/l.bin\",\"time\":\"04:30\"}"), b));
  TEST_ASSERT_TRUE(b.hasBlocklistUrl && b.hasBlocklistTime);
  TEST_ASSERT_EQUAL_STRING("https://a.example/l.bin", b.blocklistUrl.c_str());
  expectError(wrap("\"blocklist\":{},\"block\\u006cist\":{}"), "\"blocklist\" is in the file twice");
  expectError(wrap("\"blocklist\":{\"url\":\"\",\"\\u0075rl\":\"\"}"),
              "\"blocklist.url\" is in the file twice");
  // A key that is longer than the buffer is an unknown one, not cut to a known name.
  for (size_t n = 1; n < 80; n++) {
    const std::string x(n, 'x');
    TEST_ASSERT_TRUE(parse(wrap("\"blocklist" + x + "\":{\"url\":\"https://a.example/l.bin\"}"), b));
    TEST_ASSERT_FALSE(b.hasBlocklistUrl);
    TEST_ASSERT_TRUE(parse(wrap("\"blocklist\":{\"url" + x + "\":\"https://a.example/l.bin\"}"), b));
    TEST_ASSERT_EQUAL_STRING("", b.blocklistUrl.c_str());
    TEST_ASSERT_EQUAL(1, b.ignoredKeys);
  }
  // Nor does a NUL end one.
  expectError(wrap("\"blocklist\\u0000x\":{\"url\":\"https://a.example/l.bin\"}"), "NUL");
}

// Written by the code of v0.10.0 (its writeBackup()), byte for byte.
static void test_an_export_of_0_10_0_still_imports() {
  static const char kFile[] = R"json({
  "format": "esp32-s3-adblock-settings",
  "version": 1,
  "firmware": "0.10.0",
  "hostname": "s3adblock",
  "exported": "2026-12-26 14:02",
  "settings": {
    "up_pri": "quad9",
    "up_sec": "cloudflare",
    "up_doh": true,
    "up_plain": true,
    "up_cip": "",
    "up_cip2": "",
    "up_cname": "",
    "up_cdoh": false,
    "pad": true,
    "ad": true,
    "blk_ttl": 10,
    "ff_canary": true,
    "icloud": false,
    "priv_rev": true,
    "tz": "CET-1CEST,M3.5.0,M10.5.0/3",
    "log": 2,
    "rb_mode": "off",
    "rb_day": 0,
    "rb_time": "04:00"
  },
  "blocklist": {
    "url": "https://example.com/list.bin",
    "time": "03:15"
  },
  "rules": {
    "block": [
      "ads.example.com",
      "tracker.net"
    ],
    "allow": [
      "cdn.example.com"
    ]
  },
  "bans": [
    "192.168.1.50"
  ]
}
)json";
  Backup b;
  char why[config::kMaxWhy] = "";
  TEST_ASSERT_TRUE_MESSAGE(parse(kFile, b, why, sizeof(why)), why);
  TEST_ASSERT_EQUAL(0, b.ignoredKeys);
  TEST_ASSERT_TRUE(b.hasSettings && b.hasBlocklistUrl && b.hasBlocklistTime && b.hasBlockRules &&
                   b.hasAllowRules && b.hasBans);
  TEST_ASSERT_FALSE(b.hasNames || b.hasRewrites || b.hasProfiles);
  TEST_ASSERT_EQUAL_STRING("CET-1CEST,M3.5.0,M10.5.0/3", b.settings.timezone);
  TEST_ASSERT_EQUAL_STRING("https://example.com/list.bin", b.blocklistUrl.c_str());
  TEST_ASSERT_EQUAL(3, b.blocklistHour);
  TEST_ASSERT_EQUAL(15, b.blocklistMinute);
  TEST_ASSERT_EQUAL_STRING("ads.example.com\ntracker.net\n", textOf(b.blockRules).c_str());
  TEST_ASSERT_EQUAL_STRING("cdn.example.com\n", textOf(b.allowRules).c_str());
  TEST_ASSERT_TRUE(b.bans->banned(at(ip(192, 168, 1, 50))));
}

static void test_an_export_with_every_section_imports() {
  Backup in = sample(), out;
  in.bans->addBan(at(ip(10, 0, 0, 2), 2));  // this one makes bansByMac
  in.names = clients::makeDeviceList(HeapMemory::get());
  in.names->setName(at(ip(10, 0, 0, 2), 2), "TV", 2, clients::DeviceType::kNone);
  in.rewrites = rules::makeRewriteTable(HeapMemory::get());
  in.rewrites->add("nas.home", "192.168.1.20", 0, 0);
  in.profiles = family::makeProfileTable(HeapMemory::get());
  family::Profile p;
  p.setName("K", 1);
  uint8_t id;
  in.profiles->put(p, id);
  const std::string text = write(in);
  for (const char* k :
       {"settings", "blocklist", "rules", "bans", "bansByMac", "devices", "rewrites", "profiles"})
    TEST_ASSERT_TRUE_MESSAGE(text.find("\n  \"" + std::string(k) + "\":") != std::string::npos, k);
  char why[config::kMaxWhy] = "";
  TEST_ASSERT_TRUE_MESSAGE(parse(text, out, why, sizeof(why)), why);
  TEST_ASSERT_EQUAL_STRING(text.c_str(), write(out).c_str());
}

static void test_unknown_keys_are_skipped_and_counted() {
  Backup b;
  char why[160] = "";
  TEST_ASSERT_TRUE_MESSAGE(parse(wrap("\"future\":{\"x\":[1,2,{\"y\":null}]},\"settings\":{\"new_key\":5,"
                                      "\"log\":1},\"rules\":{\"maybe\":[]},\"blocklist\":{\"etag\":\"x\"},"
                                      "\"firmware\":\"9.9.9\",\"hostname\":\"h\",\"exported\":\"now\""),
                                 b, why, sizeof(why)),
                           why);
  TEST_ASSERT_EQUAL(4u, b.ignoredKeys);
  TEST_ASSERT_EQUAL(1, b.settings.logLevel);
}

// ---- permanent DNS rewrites -------------------------------------------------------

static std::string rewritesOf(const Backup& b) {
  std::string out;
  rules::RewriteView v;
  for (size_t i = 0; b.rewrites && i < b.rewrites->size(); i++)
    if (b.rewrites->view(i, 0, v))
      out += std::string(v.domain) + "=" + v.target + (v.permanent() ? ";" : "~;");
  return out;
}

static void test_rewrites_round_trip_without_the_timed_ones() {
  Backup in;
  in.rewrites = rules::makeRewriteTable(HeapMemory::get());
  in.rewrites->add("nas.home", "192.168.1.20", 0, 0);
  in.rewrites->add("nas.home", "fd00::20", 0, 0);
  in.rewrites->add("tmp.home", "192.168.1.21", 60, 0);
  in.rewrites->add("*.dev.home", "nas.home", 0, 0);
  const std::string text = write(in);
  TEST_ASSERT_NULL(strstr(text.c_str(), "tmp.home"));
  Backup out;
  char why[config::kMaxWhy] = "";
  TEST_ASSERT_TRUE_MESSAGE(parse(text, out, why, sizeof(why)), why);
  TEST_ASSERT_TRUE(out.hasRewrites);
  TEST_ASSERT_EQUAL_STRING("nas.home=192.168.1.20;nas.home=fd00::20;*.dev.home=nas.home;",
                           rewritesOf(out).c_str());
  TEST_ASSERT_EQUAL_STRING(text.c_str(), write(out).c_str());
  // A file of v0.10.0 has no such section: the device keeps its rewrites.
  TEST_ASSERT_TRUE(parse(wrap("\"bans\":[]"), out));
  TEST_ASSERT_FALSE(out.hasRewrites);
  TEST_ASSERT_TRUE(parse(wrap("\"rewrites\":[]"), out));
  TEST_ASSERT_TRUE(out.hasRewrites && out.rewrites && out.rewrites->size() == 0);
}

static void test_bans_and_names_by_mac_round_trip() {
  Backup in, out;
  in.bans = clients::makeDeviceList(HeapMemory::get());
  in.names = clients::makeDeviceList(HeapMemory::get());
  clients::DeviceKey shared = at(ip(10, 0, 0, 3), 3), noAddress = at(0, 4);
  shared.shared = true;
  in.bans->addBan(at(ip(10, 0, 0, 1)));
  in.bans->addBan(at(ip(10, 0, 0, 2), 2));
  in.bans->addBan(shared);
  in.bans->addBan(noAddress);
  const std::string name = "Dana's \"phone\" \xF0\x9F\x93\xB1";
  in.names->setName(at(ip(10, 0, 0, 2), 2), name.data(), name.size(), clients::DeviceType::kPhone);
  in.names->setName(shared, "TV", 2, clients::DeviceType::kNone);
  in.names->setName(at(ip(10, 0, 0, 9)), "", 0, clients::DeviceType::kSmart);
  const std::string text = write(in);
  char why[config::kMaxWhy] = "";
  TEST_ASSERT_TRUE_MESSAGE(parse(text, out, why, sizeof(why)), why);
  TEST_ASSERT_EQUAL(0, out.ignoredKeys);
  TEST_ASSERT_EQUAL(4, out.bans->bans());
  TEST_ASSERT_TRUE(out.bans->banned(at(ip(10, 0, 0, 77), 2)));   // wherever it is
  TEST_ASSERT_FALSE(out.bans->banned(at(ip(10, 0, 0, 77), 3)));  // shared: that address only
  TEST_ASSERT_TRUE(out.bans->banned(at(ip(10, 0, 0, 3), 3)));
  TEST_ASSERT_TRUE(out.bans->banned(at(ip(10, 0, 0, 8), 4)));
  TEST_ASSERT_EQUAL(3, out.names->named());
  const int i = out.names->matchName(at(ip(10, 0, 0, 77), 2));
  TEST_ASSERT_EQUAL_STRING(name.c_str(), out.names->name(static_cast<size_t>(i)).name);
  TEST_ASSERT_EQUAL_STRING(text.c_str(), write(out).c_str());
  // v0.10.0 takes nothing but IPv4 addresses in "bans", and skips keys it doesn't know.
  const size_t from = text.find("\"bans\""), to = text.find("\"bansByMac\"");
  TEST_ASSERT_TRUE(from < to);
  TEST_ASSERT_TRUE(text.substr(from, to - from).find("00:00") == std::string::npos);
}

static void test_devices_in_a_file_are_checked() {
  const auto devices = [](const std::string& d) { return wrap("\"devices\":[" + d + "]"); };
  const std::string mac = "\"mac\":\"AA:bb:cc:dd:ee:01\"";
  Backup b;
  TEST_ASSERT_TRUE(parse(devices("{" + mac + ",\"name\":\" TV \",\"type\":\"tv\",\"new\":[1]}"), b));
  TEST_ASSERT_TRUE(b.hasNames && !b.hasBans);
  TEST_ASSERT_EQUAL(1, b.ignoredKeys);
  TEST_ASSERT_EQUAL_STRING("TV", b.names->name(0).name);
  // Exported by firmware that still allowed what can't be seen: the file isn't refused for it.
  TEST_ASSERT_TRUE(parse(devices("{" + mac + ",\"name\":\"T\\u200bV\\u202e\"}"), b));
  TEST_ASSERT_EQUAL_STRING("TV", b.names->name(0).name);
  expectError(devices("{\"name\":\"x\"}"), "devices: a device without");
  expectError(devices("{\"mac\":\"aa:bb\"}"), "devices: invalid MAC");
  expectError(devices("{\"ip\":\"0.0.0.0\"}"), "devices: invalid IPv4");
  expectError(devices("{" + mac + ",\"name\":\"a\\nb\"}"), "no line breaks");
  expectError(devices("{" + mac + ",\"name\":\"" + std::string(33, 'x') + "\"}"), "up to 32 characters");
  expectError(devices("{" + mac + ",\"type\":\"toaster\"}"), "unknown type");
  expectError(devices("{" + mac + ",\"shared\":true}"), "needs an \"ip\"");
  expectError(devices("7"), "devices");
  std::string many;
  for (size_t i = 0; i <= clients::DeviceList::kMaxNamed; i++)
    many += (i ? "," : "") + std::string("{\"ip\":\"10.0.0.") + std::to_string(i + 1) + "\",\"name\":\"x\"}";
  expectError(devices(many), "more than 96");
  // A MAC in "bans" and the two keys in any order.
  TEST_ASSERT_TRUE(parse(wrap("\"bansByMac\":[{" + mac +
                              ",\"ip\":\"10.0.0.1\"}],\"bans\":[\"10.0.0.1\","
                              "\"aa:bb:cc:dd:ee:02\"]"),
                         b));
  TEST_ASSERT_EQUAL(2, b.bans->bans());
  // v0.10.0 took and exported the board itself: the rest of such a file counts.
  TEST_ASSERT_TRUE(
      parse(wrap("\"bans\":[\"127.0.0.1\",\"10.0.0.1\"],\"bansByMac\":[{\"ip\":\"127.0.0.2\"}]"), b));
  TEST_ASSERT_EQUAL(1, b.bans->bans());
  TEST_ASSERT_EQUAL(2, b.ignoredKeys);
  // What a ban was made for and where the device was last.
  TEST_ASSERT_TRUE(parse(wrap("\"bans\":[\"10.0.0.7\"],\"bansByMac\":[{" + mac +
                              ",\"ip\":\"10.0.0.7\",\"madeFor\":\"10.0.0.1\"}]"),
                         b));
  TEST_ASSERT_EQUAL(1, b.bans->bans());
  TEST_ASSERT_EQUAL_UINT32(ip(10, 0, 0, 1), b.bans->ban(0).madeFor);
  TEST_ASSERT_EQUAL_UINT32(ip(10, 0, 0, 7), b.bans->ban(0).lastIp);
  TEST_ASSERT_TRUE(write(b).find("\"madeFor\"") != std::string::npos);
  HeapMemory::limit = HeapMemory::used + 1000;
  Backup none;
  char why[config::kMaxWhy] = "";
  TEST_ASSERT_FALSE(parse(devices("{" + mac + "}"), none, why, sizeof(why)));
  TEST_ASSERT_TRUE(none.noMemory);
  HeapMemory::reset();
}

static void test_profiles_round_trip_without_their_pauses() {
  Backup in, out;
  TEST_ASSERT_NULL(strstr(write(in).c_str(), "profiles"));  // no table: they can't be read
  in.profiles = family::makeProfileTable(HeapMemory::get());
  family::Profile p;
  p.setName("Zoë", 4);
  p.safeSearch = true;
  p.helpPause = true;
  p.addService("tiktok", 6);
  p.addBedtime({0x3E, 21 * 60, 7 * 60});
  p.addRule(true, "school.example", 14);
  p.pausedUntil = family::kUntilEnded;
  uint8_t id;
  in.profiles->put(p, id);
  clients::DeviceKey d;
  TEST_ASSERT_TRUE(family::parseDevice("02:00:00:00:00:0a", 17, d));
  TEST_ASSERT_TRUE(in.profiles->setDevices(id, &d, 1) == family::Status::kOk);
  const std::string text = write(in);
  char why[config::kMaxWhy] = "";
  TEST_ASSERT_TRUE_MESSAGE(parse(text, out, why, sizeof(why)), why);
  TEST_ASSERT_TRUE(out.hasProfiles);
  TEST_ASSERT_EQUAL(0, out.ignoredKeys);
  TEST_ASSERT_EQUAL_STRING(text.c_str(), write(out).c_str());
  TEST_ASSERT_EQUAL(1, out.profiles->profileOf(d));
  TEST_ASSERT_EQUAL_INT64(0, out.profiles->at(0).pausedUntil);
  TEST_ASSERT_TRUE(out.profiles->at(0).helpPause);
  // Missing: the device keeps its own. Empty: none.
  TEST_ASSERT_TRUE(parse(wrap("\"bans\":[]"), out));
  TEST_ASSERT_FALSE(out.hasProfiles);
  TEST_ASSERT_TRUE(parse(wrap("\"profiles\":[]"), out));
  TEST_ASSERT_TRUE(out.hasProfiles && out.profiles && out.profiles->size() == 0);
  TEST_ASSERT_TRUE(parse(wrap("\"profiles\":[{\"name\":\"K\",\"services\":[\"later\"],\"new\":1}]"), out));
  TEST_ASSERT_EQUAL(2, out.ignoredKeys);
  TEST_ASSERT_FALSE(out.profiles->at(0).helpPause);  // a file from before the help page
  expectError(wrap("\"profiles\":[{\"name\":\"K\"},{\"name\":\"k\"}]"), "profiles: \"k\": there is already");
  expectError(wrap("\"profiles\":[{\"name\":\"K\",\"youtube\":\"off\"}]"), "profiles: \"youtube\" is any");
  expectError(wrap("\"profiles\":[{\"name\":7}]"), "profiles: ");
  out = Backup{};
  HeapMemory::limit = HeapMemory::used + sizeof(family::ProfileTable) + 1000;
  TEST_ASSERT_FALSE(parse(wrap("\"profiles\":[{\"name\":\"K\"}]"), out, why, sizeof(why)));
  TEST_ASSERT_TRUE(out.noMemory);
  HeapMemory::reset();
}

static void test_a_backup_without_the_rewrites_leaves_them_alone() {
  Backup in, out;  // no table: they can't be read
  util::TextBlock text(HeapMemory::get());
  config::writeBackup(in, config::BackupMeta{}, text);
  TEST_ASSERT_TRUE(text.ok());
  TEST_ASSERT_NULL(strstr(str(text).c_str(), "rewrites"));
  TEST_ASSERT_NULL(strstr(str(text).c_str(), "devices"));  // the same for names
  TEST_ASSERT_TRUE(parse(str(text), out));
  TEST_ASSERT_TRUE(out.hasSettings && out.hasBans);
  TEST_ASSERT_FALSE(out.hasRewrites || out.hasNames);
}

static void test_rewrites_are_checked_like_the_form() {
  const auto file = [](const std::string& entries) { return wrap("\"rewrites\":[" + entries + "]"); };
  const auto entry = [](const std::string& name, const std::string& answer) {
    return "{\"name\":\"" + name + "\",\"answer\":\"" + answer + "\"}";
  };
  expectError(file(entry("bad..name", "10.0.0.1")), "rewrites: \"bad..name\": invalid domain");
  expectError(file(entry("a.local", "10.0.0.1")), "answered by the device itself");
  expectError(file(entry("a.home", "10.0.0")), "rewrites: \"a.home\": answer must be");
  expectError(file("{\"name\":\"a.home\"}"), "answer must be");
  expectError(file("{\"answer\":\"10.0.0.1\"}"), "invalid domain");
  expectError(file("{\"name\":5}"), "rewrites");
  expectError(file("\"nas.home\""), "rewrites");
  expectError(wrap("\"rewrites\":{}"), "rewrites");
  expectError(file(entry("a.home", "10.0.0.1") + "," + entry("a.home", "b.home")), "remove it first");
  expectError(file(entry("a.home", "b.home") + "," + entry("b.home", "a.home")), "would loop");
  std::string many;
  for (size_t i = 0; i <= rules::RewriteTable::kMax; i++)
    many += (i ? "," : "") + entry("h" + std::to_string(i) + ".home", "10.0.0.1");
  expectError(file(many), "rewrite list full (64)");

  // The order in the file doesn't matter, and unknown keys are counted.
  Backup b;
  TEST_ASSERT_TRUE(parse(file(entry("*.x.home", "nas.x.home") + "," + entry("NAS.x.home.", "10.0.0.1")), b));
  TEST_ASSERT_EQUAL_STRING("*.x.home=nas.x.home;nas.x.home=10.0.0.1;", rewritesOf(b).c_str());
  TEST_ASSERT_TRUE(parse(file("{\"name\":\"a.home\",\"answer\":\"::1\",\"note\":[1]}"), b));
  TEST_ASSERT_EQUAL(1u, b.ignoredKeys);

  b = Backup{};  // its table would leave room
  HeapMemory::reset();
  HeapMemory::limit = HeapMemory::used + 1000;
  char why[config::kMaxWhy] = "";
  TEST_ASSERT_FALSE(parse(file(""), b, why, sizeof(why)));
  TEST_ASSERT_TRUE(b.noMemory);
  TEST_ASSERT_NOT_NULL(strstr(why, "not enough free memory for the rewrites"));
  HeapMemory::reset();
}

// The largest file: both lists full of the longest names, duplicates at the end.
static std::string longName(size_t i) {
  std::string n = std::to_string(i) + ".example.com";
  n.insert(0, 253 - n.size(), 'a');
  for (size_t at = 60; at < 230; at += 60) n[at] = '.';
  return n;
}

static Backup fullBackup() {
  Backup b;
  for (rules::RuleListPtr* to : {&b.blockRules, &b.allowRules}) {
    auto list = std::make_shared<rules::RuleList>(HeapMemory::get());
    for (size_t i = 0; i < config::kMaxBackupRules; i++) {
      const std::string n = longName(i);
      list->add({n.data(), n.size()});
    }
    *to = list;
  }
  b.bans = clients::makeDeviceList(HeapMemory::get());
  for (size_t i = 0; i < clients::DeviceList::kMaxBans; i++)
    b.bans->addBan(at(ip(255, 255, 255, static_cast<uint8_t>(200 + i)), static_cast<uint8_t>(i + 1)));
  b.names = clients::makeDeviceList(HeapMemory::get());
  const std::string quotes(clients::kMaxNameChars, '"');
  for (size_t i = 0; i < clients::DeviceList::kMaxNamed; i++)
    b.names->setName(at(ip(255, 255, 255, static_cast<uint8_t>(i + 1))), quotes.data(), quotes.size(),
                     clients::DeviceType::kSpeaker);
  b.rewrites = rules::makeRewriteTable(HeapMemory::get());
  for (size_t i = 0; i < rules::RewriteTable::kMax; i++)
    b.rewrites->add(("*." + longName(i)).c_str(), longName(i + 100).c_str(), 0, 0);
  TEST_ASSERT_EQUAL(rules::RewriteTable::kMax, b.rewrites->size());
  b.profiles = family::makeProfileTable(HeapMemory::get());
  for (size_t i = 0; i < family::ProfileTable::kMaxProfiles; i++) {
    family::Profile p;
    const std::string name = "Profile " + std::to_string(i);
    p.setName(name.data(), name.size());
    for (size_t r = 0; r < family::Profile::kMaxRules; r++) {
      const std::string n = std::to_string(r) + "." + std::string(38, 'x') + ".com";
      p.addRule(r % 2, n.data(), n.size());
    }
    uint8_t id;
    b.profiles->put(p, id);
  }
  return b;
}

static void test_the_largest_lists_round_trip() {
  const Backup in = fullBackup();
  const std::string text = write(in);
  TEST_ASSERT_LESS_THAN(config::kMaxBackupBytes, text.size());
  TEST_ASSERT_LESS_OR_EQUAL(config::backupTextSize(in), text.size());
  HeapMemory::reset();
  Backup out;
  TEST_ASSERT_TRUE(parse(text, out));
  TEST_ASSERT_TRUE(textOf(in.blockRules) == textOf(out.blockRules));
  TEST_ASSERT_TRUE(textOf(in.allowRules) == textOf(out.allowRules));
  TEST_ASSERT_TRUE(rewritesOf(in) == rewritesOf(out));
  TEST_ASSERT_LESS_THAN(40, HeapMemory::allocs);  // blocks, not one per rule
  TEST_ASSERT_TRUE(text == write(out));
}

static void test_import_without_memory_is_refused() {
  const std::string text = write(fullBackup());
  // No room for the duplicate search, for the first list, for the second one.
  for (const size_t room : {size_t{0}, size_t{100000}, size_t{450000}}) {
    HeapMemory::reset();
    HeapMemory::limit = HeapMemory::used + room;
    Backup out;
    char why[160] = "";
    TEST_ASSERT_FALSE(parse(text, out, why, sizeof(why)));
    TEST_ASSERT_NOT_NULL_MESSAGE(strstr(why, "not enough free memory"), why);
    TEST_ASSERT_TRUE(out.noMemory);
    TEST_ASSERT_FALSE(out.hasBlockRules || out.hasSettings);
  }
  HeapMemory::reset();
  Backup out;
  TEST_ASSERT_FALSE(parse("{", out));
  TEST_ASSERT_FALSE(out.noMemory);
}

static void test_export_without_memory_says_so() {
  const Backup b = fullBackup();
  HeapMemory::limit = HeapMemory::used + 200000;
  {
    util::TextBlock out(HeapMemory::get());
    config::writeBackup(b, config::BackupMeta{}, out);
    TEST_ASSERT_FALSE(out.ok());
  }
  HeapMemory::reset();
}

static void test_size_limit_and_null_reason_buffer() {
  std::string big = wrap("\"pad\":\"" + std::string(config::kMaxBackupBytes, ' ') + "\"");
  Backup b;
  expectError(big, "too large");
  TEST_ASSERT_FALSE(
      config::parseBackup(big.data(), big.size(), AppConfig{}, b, nullptr, 0, HeapMemory::get()));
}

// Escapes in strings decode before validation: "\u0061ds.com" is "ads.com", and a
// control character smuggled in through an escape is still refused.
static void test_escaped_strings_are_validated_after_decoding() {
  Backup b;
  TEST_ASSERT_TRUE(parse(wrap("\"rules\":{\"block\":[\"\\u0061ds.com\"]}"), b));
  TEST_ASSERT_EQUAL_STRING("ads.com\n", textOf(b.blockRules).c_str());
  expectError(wrap("\"rules\":{\"block\":[\"ads.com\\nevil.com\"]}"), "invalid domain");
  expectError(wrap("\"blocklist\":{\"url\":\"https://x/\\r\\n\"}"), "special characters");
}

static void test_blocklist_url_rules_are_shared_with_the_dashboard() {
  // Audit 2026-11: the dashboard only checked the https:// prefix, so a longer URL was
  // saved, silently dropped at the next boot (200-byte buffer) and exported into
  // settings files that imports refused. Both now use config::validBlocklistUrl().
  const char* why = nullptr;
  TEST_ASSERT_TRUE(config::validBlocklistUrl("", 0, &why));  // the built-in default
  TEST_ASSERT_NULL(why);
  const std::string ok = "https://example.com/list.bin";
  TEST_ASSERT_TRUE(config::validBlocklistUrl(ok.c_str(), ok.size(), &why));
  const std::string longest = "https://" + std::string(config::kMaxBlocklistUrl - 8, 'a');
  TEST_ASSERT_TRUE(config::validBlocklistUrl(longest.c_str(), longest.size(), nullptr));
  const std::string tooLong = longest + "a";
  TEST_ASSERT_FALSE(config::validBlocklistUrl(tooLong.c_str(), tooLong.size(), &why));
  TEST_ASSERT_NOT_NULL(strstr(why, "too long"));
  for (const char* bad : {"http://example.com/x", "https://", "ftp://x", "https://a b/", "https://a\tb/",
                          "https://\x7f/", "https://\xc3\xa9/"}) {
    TEST_ASSERT_FALSE_MESSAGE(config::validBlocklistUrl(bad, strlen(bad), &why), bad);
    TEST_ASSERT_NOT_NULL(why);
  }
}

static void test_query_log_level_is_exported_and_imported() {
  Backup in, out;
  TEST_ASSERT_EQUAL(SetResult::kOk, config::setField(in.settings, "qlog", "anon"));
  const std::string text = write(in);
  TEST_ASSERT_NOT_NULL(strstr(text.c_str(), "\"qlog\": \"anon\""));
  TEST_ASSERT_TRUE(parse(text, out));
  TEST_ASSERT_EQUAL(static_cast<int>(diag::QueryLogLevel::kAnon), static_cast<int>(out.settings.queryLog));
  // A file from an older version has no level: the board keeps its own.
  AppConfig off;
  config::setField(off, "qlog", "off");
  TEST_ASSERT_TRUE(parse(wrap("\"settings\":{\"blk_ttl\":42}"), out, nullptr, 0, off));
  TEST_ASSERT_EQUAL(static_cast<int>(diag::QueryLogLevel::kOff), static_cast<int>(out.settings.queryLog));
  expectError(wrap("\"settings\":{\"qlog\":\"some\"}"), "settings.qlog");
}

int main(int, char**) {
  UNITY_BEGIN();
  RUN_TEST(test_query_log_level_is_exported_and_imported);
  RUN_TEST(test_reboot_settings_keys);
  RUN_TEST(test_rewrites_round_trip_without_the_timed_ones);
  RUN_TEST(test_bans_and_names_by_mac_round_trip);
  RUN_TEST(test_devices_in_a_file_are_checked);
  RUN_TEST(test_profiles_round_trip_without_their_pauses);
  RUN_TEST(test_a_backup_without_the_rewrites_leaves_them_alone);
  RUN_TEST(test_rewrites_are_checked_like_the_form);
  RUN_TEST(test_the_largest_lists_round_trip);
  RUN_TEST(test_import_without_memory_is_refused);
  RUN_TEST(test_export_without_memory_says_so);
  RUN_TEST(test_blocklist_url_rules_are_shared_with_the_dashboard);
  RUN_TEST(test_reboot_settings_survive_nvs_round_trip);
  RUN_TEST(test_every_key_is_settable);
  RUN_TEST(test_cpu_speed_backup);
  RUN_TEST(test_a_file_without_the_help_page_leaves_the_setting);
  RUN_TEST(test_static_ip_is_neither_exported_nor_restored);
  RUN_TEST(test_hostname_is_not_restored_from_backup);
  RUN_TEST(test_rule_domain_normalisation);
  RUN_TEST(test_export_import_round_trip);
  RUN_TEST(test_export_of_defaults_and_empty_lists_round_trips);
  RUN_TEST(test_blocklist_url_in_effect);
  RUN_TEST(test_default_blocklist_urls);
  RUN_TEST(test_blocklist_url_on_boot);
  RUN_TEST(test_blocklist_url_save);
  RUN_TEST(test_blocklist_url_save_failure_changes_nothing);
  RUN_TEST(test_back_to_the_default_list_survives_a_restart);
  RUN_TEST(test_blocklist_time_is_saved_whole_or_not_at_all);
  RUN_TEST(test_missing_sections_leave_the_device_unchanged);
  RUN_TEST(test_settings_values_accept_text_too);
  RUN_TEST(test_rules_are_normalised_and_deduplicated);
  RUN_TEST(test_patterns_have_keys_of_their_own);
  RUN_TEST(test_rule_and_ban_limits);
  RUN_TEST(test_rejects_wrong_files_with_a_reason);
  RUN_TEST(test_rejects_invalid_values_with_the_field_name);
  RUN_TEST(test_failed_parse_leaves_an_empty_result);
  RUN_TEST(test_a_key_that_is_there_twice_is_refused);
  RUN_TEST(test_half_a_blocklist_section_leaves_the_other_half);
  RUN_TEST(test_keys_mean_the_same_as_in_the_browser);
  RUN_TEST(test_an_export_of_0_10_0_still_imports);
  RUN_TEST(test_an_export_with_every_section_imports);
  RUN_TEST(test_unknown_keys_are_skipped_and_counted);
  RUN_TEST(test_size_limit_and_null_reason_buffer);
  RUN_TEST(test_escaped_strings_are_validated_after_decoding);
  return UNITY_END();
}
