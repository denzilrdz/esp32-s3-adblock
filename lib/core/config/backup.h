#pragma once
// Settings file: export everything a user set on the dashboard to one JSON file and
// import it again, on the same board or a new one (ARCHITECTURE.md §8.1).
//
// Included: the settings form (config.h keys, the reboot schedule too), the blocklist
// URL and update time, custom block/allow rules, banned clients, device names and
// types, permanent DNS rewrites, the profiles with their devices. Left out on purpose:
// passwords (dashboard, OTA), Wi-Fi credentials, device hostname (metadata only), rewrites
// and allow rules with an end, pauses, statistics. A section missing from a file leaves that
// part of the device unchanged; a section that is present replaces it completely (rules, bans,
// names, permanent rewrites and profiles too).
//
// parseBackup() validates the whole file before anything is applied, so a bad file
// changes nothing.

#include <cstddef>
#include <cstdint>
#include <string>

#include "clients/device_list.h"
#include "config/config.h"
#include "family/profiles.h"
#include "hal/kv_store.h"
#include "rules/rewrites.h"
#include "rules/rule_list.h"
#include "util/block.h"

namespace config {

constexpr const char* kBackupFormat = "esp32-s3-adblock-settings";
constexpr uint32_t kBackupVersion = 1;
constexpr size_t kMaxBackupBytes = 640 * 1024;  // 2 x 1000 rules of up to 253 characters, the rest
constexpr size_t kMaxBackupRules = 1000;        // domains per list (BlocklistManager::kMaxRules)
constexpr size_t kMaxBlocklistUrl = 199;        // BlocklistManager keeps it in a 200-byte buffer

constexpr size_t kMaxWhy = 240;  // room for the longest reason of parseBackup()

struct Backup {
  bool hasSettings = false;
  AppConfig settings;

  bool hasBlocklistUrl = false, hasBlocklistTime = false;
  std::string blocklistUrl;  // "" = the built-in default list
  uint8_t blocklistHour = 2;
  uint8_t blocklistMinute = 0;

  // Normal form, no duplicates. Null counts as empty; never null after an import that has it.
  bool hasBlockRules = false, hasAllowRules = false;
  rules::RuleListPtr blockRules, allowRules;

  // Two lists, as each is there or not. Null counts as empty; never null after an import that
  // has it. Only the bans of the first and the names of the second count.
  bool hasBans = false, hasNames = false;
  clients::DeviceListPtr bans, names;

  // Permanent rewrites only, and profiles without their pauses. Null counts as empty; never null
  // after an import that has them. Firmware up to v0.10.0 skips the profiles in a file.
  bool hasRewrites = false;
  bool hasProfiles = false;
  rules::RewriteTablePtr rewrites;
  family::ProfileTablePtr profiles;

  uint32_t ignoredKeys = 0;  // unknown keys skipped (a file from newer firmware)
  bool noMemory = false;     // set by a failed parseBackup(): the file may be fine
};

struct BackupMeta {
  const char* firmware = "";
  const char* hostname = "";
  const char* exported = "";  // local time, e.g. "2026-11-07 14:02"
  // Which settings go into the file, by key and value (fieldText()); null: all. For a second blocker
  // (follow/copy.h).
  bool (*keep)(const char* key, const char* value) = nullptr;
};

// Current value of one of config::kKeys as text, in the form that setField() takes.
bool fieldText(const AppConfig& c, const char* key, char* out, size_t cap);

// A blocklist URL as the dashboard and a settings file may set it: "" (the built-in
// default) or https:// with no spaces, control or non-ASCII characters, at most
// kMaxBlocklistUrl bytes. Otherwise false and *why says what is wrong.
bool validBlocklistUrl(const char* url, size_t len, const char** why);

// Where the built-in default list used to be published: a GitHub release that became
// immutable (Dec 2026) and can no longer be updated, so it serves a stale list forever.
inline constexpr char kLegacyBlocklistUrl[] =
    "https://github.com/denzilrdz/esp32-s3-adblock/releases/download/blocklist/blocklist.bin";

// True if `url` means the built-in default list: "", `defaultUrl` itself, or
// kLegacyBlocklistUrl. The device stores none of these (it erases the key), so a
// firmware that moves the default list takes every board that uses it along.
bool isDefaultBlocklistUrl(const char* url, size_t len, const char* defaultUrl);

// NVS keys of the blocklist URL and of the ETag of the list last fetched from it.
struct BlocklistUrlKeys {
  const char* url;
  const char* etag;
};

// At boot: copies the URL to fetch the list from into `out` (cap > kMaxBlocklistUrl);
// nothing stored = `defaultUrl`. A stored default (older firmware saved its text) or
// kLegacyBlocklistUrl is erased so the board follows the default from now on, and for
// the legacy URL its ETag too. Returns true when it moved off the legacy URL.
bool loadBlocklistUrl(hal::IKeyValueStore& kv, const BlocklistUrlKeys& keys, const char* defaultUrl,
                      char* out, size_t cap);

// The URL that saving `url` would put into effect: `url` or `defaultUrl`. Compare this one to tell
// whether a URL is a different one.
const char* blocklistUrlInEffect(const char* url, size_t len, const char* defaultUrl);

// Saves a validated URL ("" = the default) and returns the one now in effect: `url` or
// `defaultUrl`. The default is not stored (key erased); the ETag is erased when the
// URL in effect differs from `current`. nullptr if NVS couldn't be written: nothing changed.
const char* saveBlocklistUrl(hal::IKeyValueStore& kv, const BlocklistUrlKeys& keys, const char* defaultUrl,
                             const char* url, size_t len, const char* current);

// Saves the time of the daily update. False: not saved, and as far as NVS still takes a write
// the stored hour is `oldHour` again: a restart must not run it at half of the new time.
bool saveBlocklistTime(hal::IKeyValueStore& kv, const char* hourKey, const char* minuteKey, uint8_t hour,
                       uint8_t minute, uint8_t oldHour);

// Writes every section of `b` (has* flags are ignored), but no `rewrites`, `devices` and
// `profiles` without their table. Out of memory: out.ok() is false. backupTextSize() is enough
// room to reserve.
void writeBackup(const Backup& b, const BackupMeta& meta, util::TextBlock& out);
size_t backupTextSize(const Backup& b);

// Parses and validates `text`. Settings start from `current`, so a file with only a
// few keys changes only those. The rule lists and rewrites go into `memory`. On failure `why` explains
// (first problem only).
bool parseBackup(const char* text, size_t len, const AppConfig& current, Backup& out, char* why,
                 size_t whyCap, util::Memory memory);

}  // namespace config
