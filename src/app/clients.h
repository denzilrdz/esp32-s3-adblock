#pragma once
// Devices, their names and bans on the device (ARCHITECTURE.md §5.9), and the global blocking
// pause: clients::DeviceStore in PSRAM with its locks. checkBanned(), record() and blockingOn()
// run in the DNS tasks for every query (short locks, no allocation), tick() and saveLearned()
// in the maintenance task, the rest in the web task.

#include <esp_timer.h>

#include "clients/device_store.h"
#include "clients/pause_timer.h"
#include "platform/arp_table.h"
#include "platform/psram.h"
#include "platform/rtos.h"
#include "platform/watchdog.h"

namespace app {

class ClientTable {
 public:
  ClientTable(hal::IFileSystem& fs, const hal::IClock& clock, hal::ILogger& log)
      : store_(fs, platform::flashPacing(clock), platform::kLargeMemory, tableLock_, arp_, log, clock),
        log_(log) {}

  // Boot, after the counters that follow address changes were loaded.
  bool begin(clients::IAddressChanges* changes, const clients::IDeviceProfiles* profiles) {
    platform::LongLockGuard file(fileLock_);
    if (!arp_.begin())
      log_.log(hal::LogLevel::kError, "clients",
               "no memory to look up MAC addresses: bans may go by address");
    return store_.begin(changes, profiles);
  }

  // DNS path ------------------------------------------------------------------
  // Adds it on first sight. `profile`: 0 = none.
  bool checkBanned(uint32_t ip, uint8_t& profile) { return store_.checkBanned(ip, &profile); }
  void record(uint32_t ip, bool blocked) { store_.record(ip, blocked); }
  void recordRefused(uint32_t ip) { store_.recordRefused(ip); }
  bool blockingOn() {
    platform::LockGuard g(pauseLock_);
    return pause_.blockingOn(nowMs());
  }

  // Web -----------------------------------------------------------------------
  clients::DeviceStore& devices() { return store_; }          // its views only: they need no file lock
  bool isBanned(uint32_t ip) { return store_.isBanned(ip); }  // only looks: GET /api/why
  clients::DeviceStatus toggleBan(const clients::DeviceKey& who, bool& banned) {
    platform::LongLockGuard file(fileLock_);
    return store_.toggleBan(who, banned);
  }
  clients::DeviceStatus setName(const clients::DeviceKey& who, const char* name, size_t len,
                                const clients::DeviceType* type) {
    platform::LongLockGuard file(fileLock_);
    return store_.setName(who, name, len, type);
  }
  clients::DeviceStatus startAgain(bool bans, bool& readable) {
    platform::LongLockGuard file(fileLock_);
    return store_.startAgain(bans, readable);
  }
  // Settings export: null if the file can't be read, or without memory.
  clients::DeviceListPtr completeBans(clients::DeviceStatus& why) {
    platform::LongLockGuard file(fileLock_);
    return store_.completeBans(why);
  }
  clients::DeviceListPtr completeNames(clients::DeviceStatus& why) {
    platform::LongLockGuard file(fileLock_);
    return store_.completeNames(why);
  }
  // Settings import.
  clients::DeviceStatus replaceBans(const clients::DeviceList& next) {
    platform::LongLockGuard file(fileLock_);
    return store_.replaceBans(next);
  }
  clients::DeviceStatus replaceNames(const clients::DeviceList& next) {
    platform::LongLockGuard file(fileLock_);
    return store_.replaceNames(next);
  }
  void pause(uint32_t seconds) {  // 0 = until resumed
    platform::LockGuard g(pauseLock_);
    pause_.pause(nowMs(), seconds);
  }
  void resume() {
    platform::LockGuard g(pauseLock_);
    pause_.resume();
  }
  uint32_t resumeInSeconds() {
    platform::LockGuard g(pauseLock_);
    return pause_.resumeInSeconds(nowMs());
  }
  clients::PauseTimer::State pauseState() {
    platform::LockGuard g(pauseLock_);
    return pause_.state(nowMs());
  }
  uint32_t totalBlocked() const { return store_.totalBlocked(); }
  uint32_t totalAllowed() const { return store_.totalAllowed(); }

  // Maintenance -----------------------------------------------------------------
  void tick() { blockingOn(); }  // ends a timed pause that is due
  // The web task may be saving, at idle priority: a watched task never waits for it.
  void saveLearned() {
    platform::TryLockGuard file(fileLock_);
    if (file) store_.saveLearned();
  }

 private:
  static uint64_t nowMs() { return static_cast<uint64_t>(esp_timer_get_time() / 1000); }

  platform::HalLock tableLock_;  // the DNS tasks take it: never held across a file or the log
  platform::Mutex pauseLock_;
  platform::LongLock fileLock_;
  platform::ArpTable arp_;
  clients::DeviceStore store_;
  clients::PauseTimer pause_;
  hal::ILogger& log_;
};

}  // namespace app
