#pragma once
// Profiles for some devices (ARCHITECTURE.md §5.11): family::ProfileStore in PSRAM with its locks.
// The DNS tasks ask the store itself (short lock, no allocation), tick() runs in the Wi-Fi
// supervisor, learn() in the maintenance task, the rest in the web task.

#include <WString.h>

#include <atomic>

#include "app/clients.h"
#include "family/profile_store.h"
#include "platform/psram.h"
#include "platform/rtos.h"
#include "platform/watchdog.h"

namespace app {

class ProfileManager {
 public:
  ProfileManager(hal::IFileSystem& fs, const hal::IClock& clock, hal::ILogger& log)
      : store_(fs, platform::flashPacing(clock), platform::kLargeMemory, tableLock_, log, clock) {}

  bool begin(const char* ownName) {
    platform::LongLockGuard file(fileLock_);
    return store_.begin(ownName);
  }

  // What needs no turn: decide(), explain(), closed(), describe(), size(), incomplete(); in the web task,
  // which makes the edits, also identify().
  const family::ProfileStore& store() const { return store_; }

  // learn() changes devices where they are: a copy needs its turn too.
  family::ProfileTablePtr copy(family::Status* why = nullptr) {
    platform::LongLockGuard file(fileLock_);
    return store_.copy(why);
  }
  // "" if there is none. Needs no turn and no memory for a copy.
  String describe(uint8_t id, family::Closure& now) const {
    char name[clients::kMaxNameBytes + 1];
    store_.describe(id, name, now);
    return name;
  }
  String nameOf(uint8_t id) const {
    family::Closure now;
    return describe(id, now);
  }

  // Edits, `was` as in the store ------------------------------------------------
  family::Status put(const family::Profile& p, uint8_t& id, const clients::DeviceKey* devices, size_t n,
                     const char* was) {
    platform::LongLockGuard file(fileLock_);
    return store_.put(p, id, devices, n, was);
  }
  family::Status remove(uint8_t id, size_t& devices, const char* was) {
    platform::LongLockGuard file(fileLock_);
    return store_.remove(id, devices, was);
  }
  family::Status assign(uint8_t id, const clients::DeviceKey& k, const char* was) {
    platform::LongLockGuard file(fileLock_);
    return store_.assign(id, k, was);
  }
  family::Status pause(uint8_t id, uint32_t minutes, const char* was) {
    platform::LongLockGuard file(fileLock_);
    return store_.pause(id, minutes, was);
  }
  family::Status replaceAll(const family::ProfileTable& next) {
    platform::LongLockGuard file(fileLock_);
    return store_.replaceAll(next);
  }
  family::ProfileStore::StartAgain startAgain() {
    platform::LongLockGuard file(fileLock_);
    return store_.startAgain();
  }

  // Other tasks -------------------------------------------------------------------
  void timeZoneChanged() { zoneChanged_.store(true); }
  void tick() { store_.tick(zoneChanged_.exchange(false)); }
  // The web task may be saving, at idle priority: a watched task never waits for it.
  void learn(ClientTable& clients) {
    platform::TryLockGuard file(fileLock_);
    if (file) store_.learn(clients.devices());
  }

 private:
  platform::HalLock tableLock_;
  platform::LongLock fileLock_;
  family::ProfileStore store_;
  std::atomic<bool> zoneChanged_{false};
};

}  // namespace app
