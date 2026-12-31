#pragma once
// The follower's side (ARCHITECTURE.md §8.7). Two tasks: the maintenance task asks the main board
// (poll()), the web task, which makes every other edit too, takes over what came (tick()). A lock
// guards what they share, never held during network, flash or logging.

#include <atomic>
#include <cstddef>
#include <cstdint>

#include "follow/copy.h"
#include "follow/exchange.h"
#include "follow/key.h"
#include "follow/wire.h"
#include "hal/clock.h"
#include "hal/kv_store.h"
#include "hal/link.h"
#include "hal/lock.h"
#include "hal/logger.h"
#include "util/block.h"
#include "util/sha256.h"

namespace follow {

// How the last attempt ended. Names for the API: noteCode(), words for the owner: noteText().
enum class Note : uint8_t {
  kNone,  // up to date
  kConnecting,
  kNoName,
  kNotPrivate,
  kSelf,
  kNoAnswer,
  kBroken,
  kNotBlocker,
  kOldMain,
  kOtherFormat,
  kWrongKey,
  kLimited,
  kForeign,
  kMainStorage,
  kMainIncomplete,
  kMainReset,
  kMainMemory,
  kMainLoop,
  kMainBusy,
  kMainEmpty,
  kNewerMain,
  kBadCopy,
  kWaitTrial,
  kWaitMain,
  kNotSaved,
  kMemory,
  kStorage,
  kCount
};
const char* noteCode(Note n);
const char* noteText(Note n);

class Follower {
 public:
  static constexpr const char* kAddressKey = "ff_addr";
  static constexpr const char* kKeyKey = "ff_key";
  static constexpr const char* kLostKey = "ff_lost";  // Unix time since when there is no good copy
  // The pairing (a hash) that has given this board a good copy: from then on an empty main board is copied
  // as well. Before that it is more likely the new one, and the two were mixed up.
  static constexpr const char* kProvenKey = "ff_proven";
  static constexpr const char* kRestartKey = "ff_restart";  // settings that this board restarted for

  static constexpr uint32_t kEveryMs = 5 * 60 * 1000;
  static constexpr uint32_t kWrongKeyMs = 15 * 60 * 1000;
  static constexpr uint32_t kSoonMs = 30 * 1000;            // main board busy; doubles up to kEveryMs
  static constexpr uint32_t kMaxPauseMs = 4 * 3600 * 1000;  // when something can't be saved again and again
  static constexpr uint32_t kPollMs = 30 * 1000;            // one poll(), however slow the other side is
  static constexpr uint32_t kStaleS = 24 * 3600;
  static constexpr uint32_t kLostAfterMs = 3600 * 1000;  // noted on flash after that; nothing before
  static constexpr uint32_t kMainYoungS = 10 * 60;

  Follower(hal::IKeyValueStore& kv, const hal::IClock& clock, hal::IRandom& random, hal::IAead& aead,
           hal::ILink& link, util::Memory memory, hal::ILock& lock, hal::ILogger& log, const char* version,
           const char* hostname);

  void begin();  // boot

  // ---- Web task
  // Follows a main board that has answered at least once: what is copied can't be edited here.
  bool on() const { return on_; }
  // Asks, but nothing is stored or changed before the first sealed answer.
  bool connecting() const { return configured_ && !on_; }

  void start(const char (&address)[kMaxAddress + 1], const PairingKey& key);
  bool stop();  // keeps everything that was copied. False: not saved, it goes on
  // Now instead of in some minutes. `takeEmpty`: also a copy of a main board without any entries.
  void askNow(bool takeEmpty);

  // Takes over what poll() has fetched. True: the board has to restart for it, once restartAllowed().
  bool tick(IBoard& board);

  // ---- Maintenance task, only with Wi-Fi. Returns within about kPollMs.
  void poll(uint32_t ownIp);
  bool due() const;

  // ---- Any task
  bool stale() const { return stale_.load(); }

  struct Status {
    const char* address;
    Note note;
    bool everOk;           // a good copy since the start of this board
    uint32_t okAgoS;       // since the last one, or since the start
    uint32_t nextS;        // until the next attempt
    uint32_t changedAgoS;  // since something was copied last; only with `changed`
    bool changed;
    bool mainUploaded;        // the main board uses a list that somebody uploaded
    const char* mainVersion;  // "" = not known
  };
  Status status() const;

 private:
  struct Job {  // what poll() needs, copied under the lock
    uint32_t generation = 0;
    char address[kMaxAddress + 1] = {0};
    DirectionKeys keys = {};
    uint8_t revision[kRevision] = {0};
  };
  struct Result {
    bool there = false;
    uint32_t generation = 0;
    Note note = Note::kNone;
    bool sealed = false;  // `head` is from the main board
    ReplyHead head;
    util::TextBlock body;
    size_t textAt = 0, textLen = 0;
  };

  Note ask(const Job& job, uint32_t ownIp, uint64_t untilMs, Result& out);
  Note take(IBoard& board, const Result& r, bool& restart);
  bool persist();
  void good();
  uint32_t pairing() const;
  void watchContact();
  void wait(uint32_t ms);
  bool knownRestart(const uint8_t (&digest)[util::kSha256Size]) const;

  hal::IKeyValueStore& kv_;
  const hal::IClock& clock_;
  hal::IRandom& random_;
  hal::IAead& aead_;
  hal::ILink& link_;
  util::Memory memory_;
  hal::ILock& lock_;
  hal::ILogger& log_;
  const char* version_;
  const char* hostname_;

  // Shared, under lock_. `asking_`: poll() is on the way.
  bool configured_ = false, asking_ = false;
  Job job_;
  uint64_t nextMs_ = 0;
  Result result_;

  // Maintenance task.
  uint32_t tokenFor_ = 0;  // generation
  uint8_t token_[kToken] = {0};
  uint64_t counter_ = 0;

  // Web task.
  bool on_ = false, takeEmpty_ = false, proven_ = false;
  PairingKey key_;
  Note note_ = Note::kNone;
  uint8_t busy_ = 0;      // times in a row that the main board was
  uint8_t failures_ = 0;  // copies in a row that couldn't be saved
  bool everOk_ = false, changed_ = false, hasRestartMark_ = false;
  bool restarted_ = false;    // the mark was there at boot
  bool restartOwed_ = false;  // for settings that are saved
  uint64_t okMs_ = 0, changedMs_ = 0, lostTriedMs_ = 0;
  int64_t lostSince_ = 0;
  bool mainUploaded_ = false;
  char mainVersion_[kVersionText] = {0};
  std::atomic<bool> stale_{false};
};

}  // namespace follow
