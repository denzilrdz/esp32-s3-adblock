#pragma once
// The profiles on a device: the table, its file /profiles.txt, and who has no internet now.
//
// An edit is saved before it applies: a copy of the table is changed, written, and then takes
// the place of the one in use, so a failed save leaves nothing to undo.
//
// decide(), explain(), profileOf(), closed(), describe() and incomplete() take the table's lock only, for a
// short time, and run in any task; so does tick(), which never touches flash. For the rest the
// callers take turns (one more lock, which is held while flash is written).

#include <atomic>

#include "clients/device_store.h"
#include "dns/message.h"
#include "family/profiles.h"
#include "hal/clock.h"
#include "hal/file_system.h"
#include "hal/lock.h"
#include "hal/logger.h"
#include "util/safe_file.h"

namespace family {

class ProfileStore final : public clients::IDeviceProfiles {
 public:
  static constexpr uint32_t kUntilResumed = UINT32_MAX;  // pause()

  // `tableLock`: the DNS tasks take it for each query of a device with a profile, so it is never
  // held across file access, logging, allocation or the reckoning of bedtimes. The device store
  // asks with its own lock held; nothing is called back from here.
  ProfileStore(hal::IFileSystem& fs, util::Pacing pacing, util::Memory memory, hal::ILock& tableLock,
               hal::ILogger& log, const hal::IClock& clock)
      : memory_(memory), lock_(tableLock), log_(log), clock_(clock), file_(fs, kPath, pacing) {}

  // Boot; false: no memory, nobody is limited. `ownName`, which must stay: the blocker's host name,
  // the one name of the network that opens the dashboard, also in a bedtime.
  bool begin(const char* ownName = "");

  // ---- DNS tasks
  // `profile`: that of the device that asks, not "Everyone".
  dns::FamilyStep decide(uint8_t profile, const dns::Query& q, dns::RewriteAnswer& rewrite) const {
    return look(profile, q, rewrite, nullptr);
  }
  // For a name that an answer leads to (judgeTarget). `out`: for GET /api/why.
  dns::ProfileStep decideTarget(uint8_t profile, const char* name, size_t len,
                                Explained* out = nullptr) const;
  // clients::IDeviceProfiles. The device store keeps the answers per client.
  uint8_t profileOf(const clients::DeviceKey& k, clients::DeviceTie& tie) const override;
  uint32_t generation() const override { return generation_.load(std::memory_order_acquire); }
  bool shared(const uint8_t* mac) const override;
  bool onlyFor(const uint8_t* mac, uint32_t ip) const override;

  // ---- GET /api/why
  dns::FamilyStep explain(uint8_t profile, const dns::Query& q, dns::RewriteAnswer& rewrite,
                          Explained& out) const {
    return look(profile, q, rewrite, &out);
  }

  // ---- Edits: anything but kOk changes nothing
  // `was`: the name that the caller knows the profile by, null: doesn't matter. An old page must not
  // change or remove another profile that got the same id.
  // ProfileTable::put() and, with `devices`, setDevices() in one step. A pause goes on.
  Status put(const Profile& p, uint8_t& id, const clients::DeviceKey* devices = nullptr,
             size_t deviceCount = 0, const char* was = nullptr);
  Status remove(uint8_t id, size_t& devices, const char* was = nullptr);
  Status assign(uint8_t profile, const clients::DeviceKey& k, const char* was = nullptr);  // 0: "Everyone"
  // `minutes`: 0 ends the pause (a bedtime goes on), kUntilResumed, or up to kMaxPauseMinutes.
  Status pause(uint8_t id, uint32_t minutes, const char* was = nullptr);
  // Settings import, also over a file that can't be read. A profile with the name of one that is
  // paused stays paused: an import must not switch the internet on.
  Status replaceAll(const ProfileTable& next);

  // Devices as the page names them, to put or assign them: each becomes the one that `seen` knows,
  // so that an address and a MAC are the same device. kOk, kNoMemory or, for a MAC that several
  // devices have now, kSharedDevice; but an entry that the profiles already have stays as it is.
  Status identify(clients::DeviceStore& seen, clients::DeviceKey* devices, size_t n) const;

  // A copy for the page or an export. Null: no memory. `why` kNotLoaded: only part was read.
  ProfileTablePtr copy(Status* why = nullptr) const;
  Closed closed(size_t index) const;  // of the profile at this place in the table
  // Its name, and why it has no internet. False: there is none (any more), "" and kNothing.
  bool describe(uint8_t id, char (&name)[clients::kMaxNameBytes + 1], Closure& now) const;
  // Whether its devices may pause the block list on the help page. Not while limits may be missing:
  // then nobody knows which devices have a profile.
  bool mayPauseList(uint8_t id) const;
  // Not all of the file could be read: limits may be missing. It stays as it is, and edits are
  // refused, until it can be read again, startAgain() or replaceAll().
  bool incomplete() const { return incomplete_; }
  size_t size() const { return size_; }  // profiles, for any task

  enum class StartAgain { kNotNeeded, kReadable, kDone, kNotSaved, kNoMemory };
  StartAgain startAgain();  // as rules::RewriteStore: what could be read replaces the file

  // ---- Maintenance
  // Every few seconds, one task: starts and ends bedtimes and pauses. `now`: the time zone was
  // changed.
  void tick(bool now = false);
  // Also ends for good a pause that was made while the clock was ahead.
  // What was found out about devices applies at once. It is saved at once when a device chosen by
  // address turns out to have a MAC, which happens once for each. The rest is up to the devices, as
  // often as they like: saved with the next edit, or an hour after the last save. A failed save is
  // tried again after a minute.
  void learn(clients::DeviceStore& seen);
  static constexpr uint32_t kSaveMovesMs = 3600 * 1000;

 private:
  int64_t pauseOfRenamed(const ProfileTable& next, size_t i) const;
  static constexpr const char* kPath = "/profiles.txt";
  static constexpr uint32_t kRetryMs = 60000;

  dns::FamilyStep look(uint8_t profile, const dns::Query& q, dns::RewriteAnswer& rewrite,
                       Explained* explained) const;
  enum class Read { kOk, kDamaged, kNoMemory };
  Read load(bool boot);
  bool loaded() { return !file_.loadIncomplete() || load(false) == Read::kOk; }
  template <typename Fn>
  Status edit(uint8_t id, const char* was, Fn change);
  Status commit(const ProfileTablePtr& next, util::SaveMode mode);
  bool write(const ProfileTable& t, util::SaveMode mode);
  void use(const ProfileTablePtr& next);
  void endPausesByMistake();

  util::Memory memory_;
  hal::ILock& lock_;
  hal::ILogger& log_;
  const hal::IClock& clock_;
  util::SafeFile file_;
  std::atomic<uint32_t> generation_{0};
  std::atomic<bool> incomplete_{false};
  std::atomic<size_t> size_{0};
  const char* ownName_ = "";
  size_t readBytes_ = 0;                // of an incomplete file: how much the table is made from
  bool found_ = false, moved_ = false;  // learn(): not saved yet
  uint64_t savedMs_ = 0, retryAtMs_ = 0;
  Closed nextClosed_[ProfileTable::kMaxProfiles];  // use(): not on the web task's small stack
  // lock_:
  ProfileTablePtr table_;
  Closed closed_[ProfileTable::kMaxProfiles];  // of the profiles in table_
  // tick() only:
  uint32_t reckonedFor_ = 0;
  int64_t reckonedAt_ = 0, checkAt_ = 0;
  bool reckoned_ = false;
};

// Devices of `t` that go by a MAC which several devices have now, so that nobody knows which one is
// meant. `first`: the MAC of the first one.
size_t sharedMacs(const ProfileTable& t, clients::DeviceStore& seen, char (&first)[clients::kMacText]);

}  // namespace family
