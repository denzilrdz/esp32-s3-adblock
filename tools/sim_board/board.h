#pragma once
// A blocker without hardware, as far as a second blocker sees it: the settings, rules, bans, names,
// rewrites and profiles of lib/core with their real files, and the real code for following
// (lib/core/follow). tools/sim_board/main.cpp puts HTTP around it, test_follow uses it directly.

#include <cstdlib>
#include <functional>
#include <map>
#include <mutex>
#include <string>

#include "blocklist/index.h"
#include "blocklist/matcher.h"
#include "clients/device_store.h"
#include "config/backup.h"
#include "config/config.h"
#include "family/profile_store.h"
#include "follow/service.h"
#include "rules/rewrite_store.h"
#include "rules/rule_store.h"
#include "soft_gcm.h"

namespace sim {

struct Lock final : hal::ILock {
  void lock() override { m.lock(); }
  void unlock() override { m.unlock(); }
  std::mutex m;
};

struct Arp final : hal::IArpTable {
  bool macOf(uint32_t address, uint8_t (&mac)[6]) override {
    const auto it = table.find(address);
    if (it == table.end()) return false;
    const uint8_t m[6] = {2, 0, 0, 0, 0, it->second};
    memcpy(mac, m, 6);
    return true;
  }
  std::map<uint32_t, uint8_t> table;
};

constexpr const char* kDefaultList = "https://lists.example/blocklist.bin";

class Board final : public follow::IBoard {
 public:
  Board(hal::IFileSystem& files, hal::IKeyValueStore& settingsStore, hal::IClock& boardClock,
        hal::IRandom& random, hal::ILink& link, hal::ILogger& log, util::Memory memory, const char* version,
        const char* hostname)
      : fs(files),
        kv(settingsStore),
        clock(boardClock),
        store(files, {}, memory, matcher, ruleLock, log, boardClock),
        devices(files, {}, memory, deviceLock, arp, log, boardClock),
        rewrites(files, {}, memory, rewriteLock, log, boardClock),
        profiles(files, {}, memory, profileLock, log, boardClock),
        source(settingsStore, files, boardClock, random, gcm, memory, version),
        follower(settingsStore, boardClock, random, gcm, link, memory, followLock, log, version, hostname),
        service(source, follower, boardClock) {}

  void begin() {
    config::load(kv, config);
    char text[config::kMaxBlocklistUrl + 1];
    config::loadBlocklistUrl(kv, kUrl, kDefaultList, text, sizeof(text));
    url = text;
    uint32_t v = 0;
    if (kv.getU32("bl_hour", v)) hour = static_cast<uint8_t>(v);
    if (kv.getU32("bl_min", v)) minute = static_cast<uint8_t>(v);
    store.begin(true);
    profiles.begin("");
    devices.begin(nullptr, &profiles);
    rewrites.begin();
    service.begin();
  }

  // ---- follow::IBoard, as src/web/dashboard_follow.cpp has it
  bool storageOk() override { return storage; }
  const config::AppConfig& settings() override { return config; }
  void collect(follow::Collected& out) override {
    collected++;
    config::Backup& b = out.data;
    rules::RuleStatus block, allow;
    clients::DeviceStatus bans, names;
    family::Status limits;
    bool noRoom = false;
    b.settings = config;
    if (url != kDefaultList) b.blocklistUrl = url;
    b.blocklistHour = hour;
    b.blocklistMinute = minute;
    b.blockRules = store.complete(false, &block);
    b.allowRules = store.complete(true, &allow);
    b.bans = devices.completeBans(bans);
    b.names = devices.completeNames(names);
    b.rewrites = rewrites.permanent(noRoom);
    b.profiles = profiles.copy(&limits);
    if (limits == family::Status::kNotLoaded) b.profiles.reset();
    out.noMemory = noRoom || block == rules::RuleStatus::kNoMemory || allow == rules::RuleStatus::kNoMemory ||
                   bans == clients::DeviceStatus::kNoMemory || names == clients::DeviceStatus::kNoMemory ||
                   limits == family::Status::kNoMemory;
    if (collectNoMemory) out.noMemory = true;
    out.uploaded = uploaded;
  }
  bool save(follow::Part part, const config::Backup& b) override {
    if (beforeSave && !beforeSave(part)) return false;
    saved |= follow::partBit(part);
    switch (part) {
      case follow::Part::kSettings:
        if (!config::save(kv, b.settings)) return false;
        config = b.settings;
        return true;
      case follow::Part::kListUrl: {
        const char* now = config::saveBlocklistUrl(kv, kUrl, kDefaultList, b.blocklistUrl.c_str(),
                                                   b.blocklistUrl.size(), url.c_str());
        if (!now) return false;
        url = std::string(now);
        return true;
      }
      case follow::Part::kListTime:
        if (!config::saveBlocklistTime(kv, "bl_hour", "bl_min", b.blocklistHour, b.blocklistMinute, hour))
          return false;
        hour = b.blocklistHour;
        minute = b.blocklistMinute;
        return true;
      case follow::Part::kRules: {
        rules::RuleStatus block, allow;
        store.replaceBoth(b.blockRules, b.allowRules, block, allow);
        return block == rules::RuleStatus::kOk && allow == rules::RuleStatus::kOk;
      }
      case follow::Part::kBans: return devices.replaceBans(*b.bans) == clients::DeviceStatus::kOk;
      case follow::Part::kNames: return devices.replaceNames(*b.names) == clients::DeviceStatus::kOk;
      case follow::Part::kRewrites: {
        size_t ended = 0;
        bool noRoom = false;
        return rewrites.replacePermanent(*b.rewrites, ended, noRoom);
      }
      case follow::Part::kProfiles: return profiles.replaceAll(*b.profiles) == family::Status::kOk;
    }
    return false;
  }
  bool restartAllowed() override { return !trial; }

  hal::IFileSystem& fs;
  hal::IKeyValueStore& kv;
  hal::IClock& clock;
  Lock ruleLock, deviceLock, rewriteLock, profileLock, followLock;
  Arp arp;
  blocklist::IndexHolder index;
  blocklist::Matcher matcher{index};
  rules::RuleStore store;
  clients::DeviceStore devices;
  rules::RewriteStore rewrites;
  family::ProfileStore profiles;
  SoftGcm gcm;
  config::AppConfig config;
  std::string url;
  uint8_t hour = 2, minute = 0;
  follow::Source source;
  follow::Follower follower;
  follow::Service service;

  bool storage = true, trial = false, uploaded = false;
  bool collectNoMemory = false;
  std::function<bool(follow::Part)> beforeSave;  // false: this part can't be saved
  uint32_t saved = 0;                            // parts, as follow::partBit()
  int collected = 0;

 private:
  static constexpr config::BlocklistUrlKeys kUrl{"bl_url", "bl_etag"};
};

}  // namespace sim
