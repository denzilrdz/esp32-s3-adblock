#pragma once
// The profiles on a device: the table, its file /profiles.txt, and who has no internet now.
//
// An edit is saved before it applies: a copy of the table is changed, written, and then takes
// the place of the one in use, so a failed save leaves nothing to undo.
//
// decide(), explain(), profileOf(), closed() and incomplete() take the table's lock only, for a
// short time, and run in any task; so does tick(), which never touches flash. For the rest the
// callers take turns (one more lock, which is held while flash is written).

#include <atomic>

#include "dns/message.h"
#include "family/profiles.h"
#include "hal/clock.h"
#include "hal/file_system.h"
#include "hal/lock.h"
#include "hal/logger.h"
#include "util/safe_file.h"

namespace family {

class ProfileStore {
 public:
  static constexpr uint32_t kUntilResumed = UINT32_MAX;  // pause()
  static constexpr uint32_t kMaxPauseMinutes = 7 * 24 * 60;

  // `tableLock`: the DNS tasks take it for each query of a device with a profile, so it is never
  // held across file access, logging, allocation or the reckoning of bedtimes.
  ProfileStore(hal::IFileSystem& fs, util::Pacing pacing, util::Memory memory, hal::ILock& tableLock,
               hal::ILogger& log, const hal::IClock& clock)
      : memory_(memory), lock_(tableLock), log_(log), clock_(clock), file_(fs, kPath, pacing) {}

  bool begin();  // boot; false: no memory, nobody is limited

  // ---- DNS tasks
  // `profile`: profileOf() of the device that asks. "Everyone" costs one comparison.
  dns::FamilyStep decide(uint8_t profile, const dns::Query& q, dns::RewriteAnswer& rewrite) const {
    return profile == kEveryoneId ? dns::FamilyStep::kNone : look(profile, q, rewrite, nullptr);
  }
  // Goes through up to 96 devices: keep the result per client while generation() is the same.
  uint8_t profileOf(const uint8_t* mac, uint32_t ip) const;
  uint32_t generation() const { return generation_.load(std::memory_order_acquire); }

  // ---- GET /api/why
  dns::FamilyStep explain(uint8_t profile, const dns::Query& q, dns::RewriteAnswer& rewrite,
                          Explained& out) const {
    return profile == kEveryoneId ? dns::FamilyStep::kNone : look(profile, q, rewrite, &out);
  }

  // ---- Edits: anything but kOk changes nothing
  // ProfileTable::put() and, with `devices`, setDevices() in one step. A pause goes on.
  Status put(const Profile& p, uint8_t& id, const Device* devices = nullptr, size_t deviceCount = 0);
  Status remove(uint8_t id, size_t& devices);
  Status assign(const Device& d);
  // `minutes`: 0 ends the pause (a bedtime goes on), kUntilResumed, or up to kMaxPauseMinutes.
  Status pause(uint8_t id, uint32_t minutes);
  // Settings import, also over a file that can't be read. A profile with the name of one that is
  // paused stays paused: an import must not switch the internet on.
  Status replaceAll(const ProfileTable& next);

  // A copy for the page or an export. Null: no memory. `why` kNotLoaded: only part was read.
  ProfileTablePtr copy(Status* why = nullptr) const;
  Closed closed(size_t index) const;  // of the profile at this place in the table
  bool incomplete() const { return incomplete_; }

  enum class StartAgain { kNotNeeded, kReadable, kDone, kNotSaved, kNoMemory };
  StartAgain startAgain();  // as rules::RewriteStore: what could be read replaces the file

  // ---- Maintenance
  // Every few seconds, one task: starts and ends bedtimes and pauses. `now`: the time zone was
  // changed.
  void tick(bool now = false);
  // A device was seen at `ip`. Not for a MAC that several devices share. True: noted, or nothing
  // new; false: not saved, tried again after a minute.
  bool learn(const uint8_t* mac, uint32_t ip);

 private:
  static constexpr const char* kPath = "/profiles.txt";
  static constexpr uint32_t kRetryMs = 60000;
  struct States {
    Closed at[ProfileTable::kMaxProfiles];
  };

  dns::FamilyStep look(uint8_t profile, const dns::Query& q, dns::RewriteAnswer& rewrite,
                       Explained* explained) const;
  enum class Read { kOk, kDamaged, kNoMemory };
  Read load(bool boot);
  bool loaded() { return !file_.loadIncomplete() || load(false) == Read::kOk; }
  template <typename Fn>
  Status edit(Fn change);
  Status commit(const ProfileTablePtr& next, util::SaveMode mode);
  bool write(const ProfileTable& t, util::SaveMode mode);
  void use(const ProfileTablePtr& next);
  States reckon(const ProfileTable& t) const;

  util::Memory memory_;
  hal::ILock& lock_;
  hal::ILogger& log_;
  const hal::IClock& clock_;
  util::SafeFile file_;
  std::atomic<uint32_t> generation_{0};
  std::atomic<bool> incomplete_{false};
  uint64_t retryAtMs_ = 0;  // learn()
  // lock_:
  ProfileTablePtr table_;
  States states_;
  // tick() only:
  uint32_t reckonedFor_ = 0;
  int64_t reckonedAt_ = 0, checkAt_ = 0;
  bool reckoned_ = false, synced_ = false;
};

}  // namespace family
