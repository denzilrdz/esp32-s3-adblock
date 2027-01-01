#pragma once
// Devices on the network: who asks (client_directory.h), what the owner said about them
// (device_list.h) and the files of that. Names and bans follow a device to a new address.
//
// How a device is recognised. A device asks the network for our hardware address before it can
// send its first query, and lwIP notes the sender of that request in its ARP table. So the first
// lookup from an address reads that table before it is decided (hal::IArpTable: no waiting,
// nothing sent), and again when the last check is over kRecheckMs old. Hence:
//   - a banned device with a new address is blocked from its first lookup, if the network stack
//     knows it by then. If not, lookups pass until a later one finds the MAC: our first
//     answer makes the stack ask for it, and it is looked up again every kRetryMs;
//   - an address taken over by another device is free of the ban at once if nobody asked from it
//     for kRecheckMs, else after that time at the latest;
//   - behind another router no MAC is ever found: names and bans go by address there.
// None of this depends on the maintenance task, which can be busy for minutes.
//
// Two devices behind one MAC: the second one inherits a ban at first, as if the banned one had a
// new address. When both have come back in turn they are `shared`, and the ban goes back to the
// address it was made for, which the list never forgets.
//
// checkBanned(), record() and the views take `lock` only, for short times, and never allocate.
// For the rest the callers take turns (one more lock, held while flash is written). A change by
// the owner is saved before it applies; what learn() finds out meanwhile it finds again.

#include <atomic>

#include "clients/client_directory.h"
#include "clients/device_list.h"
#include "hal/arp_table.h"
#include "hal/clock.h"
#include "hal/file_system.h"
#include "hal/lock.h"
#include "hal/logger.h"
#include "util/block.h"
#include "util/safe_file.h"

namespace clients {

// Counters that go by address (the chart counters): what was counted for `from` belongs to `to`.
// Called from the DNS tasks, outside the store's lock.
class IAddressChanges {
 public:
  virtual ~IAddressChanges() = default;
  virtual void addressChanged(uint32_t from, uint32_t to) = 0;
};

// What else goes by device: its profile (family/profile_store.h). Asked in the DNS tasks and under
// the store's lock, so it is quick and calls nothing here.
class IDeviceProfiles {
 public:
  virtual ~IDeviceProfiles() = default;
  virtual uint32_t generation() const = 0;  // another one: the answers below may have changed
  // 0: none. Else `tie` is how the entry knows the device.
  virtual uint8_t profileOf(const DeviceKey& k, DeviceTie& tie) const = 0;
  virtual bool shared(const uint8_t* mac) const = 0;                // as DeviceList
  virtual bool onlyFor(const uint8_t* mac, uint32_t ip) const = 0;  // as DeviceList, but true without any
};

enum class DeviceStatus {
  kOk,
  kUnknown,    // no such device
  kShared,     // several devices have this MAC: only an address says which one
  kFull,       // kMaxBans or kMaxNamed reached
  kNotSaved,   // storage full or failing: nothing changed
  kNotLoaded,  // the file can't be read, and saving would lose what is in it
  kNoMemory,   // nothing changed
  kNotNeeded,  // startAgain(): everything was read
};

struct DeviceView {
  DeviceKey key;  // ip 0 = unknown now
  bool seen = false;
  bool banned = false;
  uint8_t profile = 0;
  uint32_t blocked = 0, allowed = 0;
  DeviceType type = DeviceType::kNone;
  char name[kMaxNameBytes + 1] = {0};
};

struct SeenDevice {
  DeviceKey key;  // ip 0 = unknown now
  bool settled = false, sharingEnded = false;
};

struct AddressTime {
  uint32_t ip;
  uint64_t fromMs, untilMs;  // [from, until)
};

class DeviceStore {
 public:
  static constexpr uint32_t kRecheckMs = 2000;
  static constexpr uint32_t kRetryMs = 200;
  static constexpr uint8_t kQuickTries = 10;                // after that a miss waits kRecheckMs too
  static constexpr uint32_t kSaveEveryMs = 10 * 60 * 1000;  // what was found out, not the owner's changes
  static constexpr size_t kMaxTimes = ClientEntry::kPast + 1;

  DeviceStore(hal::IFileSystem& fs, util::Pacing pacing, util::Memory memory, hal::ILock& lock,
              hal::IArpTable& arp, hal::ILogger& log, const hal::IClock& clock)
      : memory_(memory),
        lock_(lock),
        arp_(arp),
        log_(log),
        clock_(clock),
        banFile_(fs, "/banned.txt", pacing),
        nameFile_(fs, "/devices.txt", pacing) {}
  ~DeviceStore();
  DeviceStore(const DeviceStore&) = delete;
  DeviceStore& operator=(const DeviceStore&) = delete;

  // Boot. What can be read of the files applies. False: no memory, then nobody is banned or counted.
  bool begin(IAddressChanges* changes, const IDeviceProfiles* profiles = nullptr);

  // DNS tasks: one call per query, adds the client. True if it is banned. `profile`: that of the
  // device, 0 = none.
  bool checkBanned(uint32_t ip, uint8_t* profile = nullptr);
  void record(uint32_t ip, bool blocked);
  void recordRefused(uint32_t ip);  // recorded as allowed, but its answer is refused

  // Views, any task.
  bool isBanned(uint32_t ip);      // only looks: GET /api/why
  uint8_t profileOf(uint32_t ip);  // the same
  // The device behind an address, as recognised by now. kNotYet: it can still turn out to be one
  // that is known by its MAC. After kQuickTries it goes by address (behind another router).
  enum class Known : uint8_t { kUnseen, kNotYet, kYes };
  Known whoIs(uint32_t ip, DeviceKey& out);
  bool seen(size_t i, SeenDevice& out);         // since boot, one at a time; false: no more
  bool describe(uint32_t ip, DeviceView& out);  // the device that has this address; false: unknown
  // One at a time: first those seen since boot, then the others with a name or ban. Start with
  // `cursor` 0; false: no more.
  bool next(size_t& cursor, DeviceView& out);
  // The addresses of the device that has `ip`, with their times. 0: unknown.
  size_t addresses(uint32_t ip, AddressTime (&out)[kMaxTimes]);
  uint32_t totalBlocked() const { return totalBlocked_; }
  uint32_t totalAllowed() const { return totalAllowed_; }
  // The file can't be read completely: what could be read applies, and changes are refused.
  bool namesIncomplete() const { return incomplete_[false]; }
  bool bansIncomplete() const { return incomplete_[true]; }

  // The device that the owner means, as it is known now, to tie something else to it. One never
  // seen stays as it is. Only kOk, kShared, kNoMemory.
  DeviceStatus identify(const DeviceKey& who, DeviceKey& out);

  // The owner's changes. `who`: an address, or a MAC (then `ip` is 0).
  DeviceStatus toggleBan(const DeviceKey& who, bool& banned);
  // Without `type` a device keeps the one it has. No name and no type: removes the entry.
  DeviceStatus setName(const DeviceKey& who, const char* name, size_t len, const DeviceType* type);
  // Settings file: copies, or null (`why`: kNotLoaded, kNoMemory).
  DeviceListPtr completeBans(DeviceStatus& why) { return complete(banFile_, true, why); }
  DeviceListPtr completeNames(DeviceStatus& why) { return complete(nameFile_, false, why); }
  // Also over a file that can't be read.
  DeviceStatus replaceBans(const DeviceList& next) { return replace(next, true); }
  DeviceStatus replaceNames(const DeviceList& next) { return replace(next, false); }
  // Gives up bans or names that can't be read: those that could be stay. kOk: done, or (`readable`)
  // the file could be read this time.
  DeviceStatus startAgain(bool bans, bool& readable);

  // Maintenance task: MACs and addresses found out since, at most every kSaveEveryMs.
  void saveLearned();

 private:
  struct Tables {
    ClientDirectory clients;
    DeviceList list;
  };
  // Which file, and its part of the list.
  util::SafeFile& file(bool bans) { return bans ? banFile_ : nameFile_; }
  // Into the list: all of the file or, at boot, what could be read of it. Later only if that is more
  // than before.
  DeviceStatus load(bool bans, bool boot);
  DeviceListPtr copy();
  DeviceListPtr complete(util::SafeFile& f, bool bans, DeviceStatus& why);
  DeviceStatus replace(const DeviceList& next, bool bans);
  DeviceStatus save(const DeviceList& next, bool bans, util::SaveMode mode);
  void apply(const DeviceList& next);
  DeviceStatus resolve(const DeviceKey& who, DeviceKey& out, bool& known);

  // The caller holds lock_ for these.
  bool checkDue(const ClientEntry& e, uint64_t nowMs) const;
  void refresh(ClientEntry& e, uint64_t nowMs, uint32_t profilesRevision);
  uint8_t profileFor(const DeviceKey& k) const;
  bool count(ClientEntry& e);
  bool elsewhere(const DeviceTie& t, const DeviceKey& k) const;
  const BanEntry* banOf(const DeviceKey& k) const;
  const NameEntry* nameOf(const DeviceKey& k) const;
  bool learned(DeviceList::Changed c);
  void fill(const DeviceKey& k, DeviceView& out) const;
  bool unseen(size_t i, DeviceView& out) const;

  util::Memory memory_;
  hal::ILock& lock_;
  hal::IArpTable& arp_;
  hal::ILogger& log_;
  const hal::IClock& clock_;
  IAddressChanges* changes_ = nullptr;
  const IDeviceProfiles* profiles_ = nullptr;
  util::SafeFile banFile_, nameFile_;
  Tables* t_ = nullptr;        // from memory_, set once in begin(); its content: lock_
  uint32_t listRevision_ = 1;  // lock_; bumped whenever the list changes
  // What learn() changed: bumped under lock_, saved by saveLearned().
  uint32_t learned_[2] = {0, 0}, savedLearned_[2] = {0, 0};  // names, bans
  uint64_t saveAtMs_ = 0;                                    // saveLearned() only
  std::atomic<uint32_t> totalBlocked_{0}, totalAllowed_{0};
  std::atomic<bool> incomplete_[2] = {{false}, {false}};  // names, bans
  size_t readBytes_[2] = {0, 0};  // names, bans: how much of the file the list was read from
};

}  // namespace clients
