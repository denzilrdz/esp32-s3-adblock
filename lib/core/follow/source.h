#pragma once
// The main board's side (ARCHITECTURE.md §8.7): the pairing key, and the answers to a follower. It
// only answers, and changes nothing on this board. Web task only.

#include <cstddef>
#include <cstdint>

#include "auth/auth.h"
#include "follow/copy.h"
#include "follow/key.h"
#include "follow/wire.h"
#include "hal/clock.h"
#include "hal/file_system.h"
#include "hal/kv_store.h"
#include "util/block.h"

namespace follow {

class Source {
 public:
  static constexpr const char* kKeyKey = "fm_key";        // NVS: mark, then key
  static constexpr const char* kMarkPath = "/follow.id";  // the same mark, on the file system
  static constexpr size_t kMark = 8;
  // Learned addresses change what a follower gets without a request of the owner.
  static constexpr uint32_t kTrustMs = 3600 * 1000;
  static constexpr uint32_t kCopyEveryMs = 5000;

  Source(hal::IKeyValueStore& kv, hal::IFileSystem& fs, const hal::IClock& clock, hal::IRandom& random,
         hal::IAead& aead, util::Memory memory, const char* version);

  void begin();  // boot, once the storage is there
  bool hasKey() const { return hasKey_; }
  // The storage, or a list that couldn't be read, was started again after the key was made. What is
  // there now isn't what the owner had,
  // so no follower gets it until there is a new key.
  bool storageReset() const { return hasKey_ && !marked_; }

  // A new key; an old one stops working. False: not saved, the old one stays.
  bool makeKey(char (&text)[kKeyText]);
  bool removeKey();

  // Before a list that can't be read is started again (Service::startAgain()): no copy from now on. False:
  // that can't be saved. goOn(): nothing was lost after all.
  bool holdBack();
  void goOn();

  // The owner may have changed something that is copied.
  void changed() { known_ = false; }

  // POST /api/follow/pull. Returns the HTTP status; 200: `out` is the sealed reply. Everything else is
  // the same for every wrong request, and so says nothing about whether there is a key.
  int answer(uint32_t clientIp, const char* hex, size_t len, IBoard& board, util::TextBlock& out);
  uint32_t retryAfterSeconds(uint32_t clientIp) { return guard_.retryAfterSeconds(clientIp); }

  struct Seen {
    bool any = false;
    uint64_t atMs = 0;
    uint32_t ip = 0;
    char version[kVersionText] = {0};
    char host[kHostText] = {0};
    bool upToDate = false;  // it has everything
    Reason refused = Reason::kNone;
  };
  const Seen& seen() const { return seen_; }

 private:
  bool readMark(uint8_t (&mark)[kMark]) const;
  bool writeMark(const uint8_t (&mark)[kMark]);
  Reason makeCopy(IBoard& board, const Request& r, ReplyHead& head, util::TextBlock& out);

  hal::IKeyValueStore& kv_;
  hal::IFileSystem& fs_;
  const hal::IClock& clock_;
  hal::IRandom& random_;
  hal::IAead& aead_;
  util::Memory memory_;
  const char* version_;
  auth::LoginGuard guard_;  // its own: a wrong key never locks the owner out

  bool hasKey_ = false, marked_ = false, heldBack_ = false;
  DirectionKeys keys_ = {};
  bool hasToken_ = false;  // made with the first request, when the radio runs
  uint8_t token_[kToken] = {0};
  uint64_t counter_ = 0;
  bool known_ = false;  // revision_ is that of what this board has
  uint8_t revision_[kRevision] = {0};
  uint8_t flags_ = 0;
  uint64_t knownAtMs_ = 0;
  bool copied_ = false;
  uint64_t copiedAtMs_ = 0;
  Seen seen_;
};

}  // namespace follow
