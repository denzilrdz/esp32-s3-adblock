#pragma once
// Keys for programs that shouldn't hold the dashboard password (ARCHITECTURE.md §9). Each opens its own
// routes and nothing else: the read-only key GET /metrics and GET /api/summary, the pause key /api/pause.
// None until the owner makes one. It is shown once; NVS holds only its SHA-256. That is enough here (the
// password needs PBKDF2): a key is 160 random bits, so there is nothing to guess.

#include <cstddef>
#include <cstdint>

#include "hal/clock.h"
#include "hal/kv_store.h"
#include "hal/random.h"
#include "util/sha256.h"

namespace auth {

class RandomKey {
 public:
  static constexpr size_t kLength = 3 + 40;  // a prefix, "ab_" or "ap_", and lowercase hex

  bool exists() const { return exists_; }
  // Makes a key and replaces the one before. `out` gets it, once. False: not saved, the one before stays.
  // Only once the radio runs, for real randomness.
  bool make(hal::IRandom& random, char (&out)[kLength + 1]);
  bool remove();  // false: not erased, it still works
  bool verify(const char* key);
  // Seconds since the key was last used, -1 = not since the start.
  int32_t usedSecondsAgo() const;

 protected:
  RandomKey(hal::IKeyValueStore& kv, const hal::IClock& clock, const char* storeKey, const char* prefix);
  static bool eraseStored(hal::IKeyValueStore& kv, const char* storeKey);

 private:
  hal::IKeyValueStore& kv_;
  const hal::IClock& clock_;
  const char* const storeKey_;
  const char* const prefix_;
  bool exists_ = false;
  bool used_ = false;
  uint64_t usedMs_ = 0;
  uint8_t hash_[util::kSha256Size] = {0};
};

// eraseStored() is for the reset with the BOOT button (portal/reset.h). True once none is stored.
class ReadKey : public RandomKey {
 public:
  static constexpr const char* kStoreKey = "read_key";
  ReadKey(hal::IKeyValueStore& kv, const hal::IClock& clock) : RandomKey(kv, clock, kStoreKey, "ab_") {}
  static bool eraseStored(hal::IKeyValueStore& kv) { return RandomKey::eraseStored(kv, kStoreKey); }
};

class PauseKey : public RandomKey {
 public:
  static constexpr const char* kStoreKey = "pause_key";
  PauseKey(hal::IKeyValueStore& kv, const hal::IClock& clock) : RandomKey(kv, clock, kStoreKey, "ap_") {}
  static bool eraseStored(hal::IKeyValueStore& kv) { return RandomKey::eraseStored(kv, kStoreKey); }
};

// The key in "Authorization: Bearer <key>", or nullptr if the header is something else.
const char* bearerKey(const char* header);

}  // namespace auth
