#pragma once
// The read-only key (ARCHITECTURE.md §9): lets Prometheus or Home Assistant read GET /metrics and
// GET /api/summary without the dashboard password, and opens nothing else. None until the owner
// makes one. It is shown once; NVS holds only its SHA-256. That is enough here (the password needs
// PBKDF2): the key is 160 random bits, so there is nothing to guess.

#include <cstddef>
#include <cstdint>

#include "hal/clock.h"
#include "hal/kv_store.h"
#include "hal/random.h"
#include "util/sha256.h"

namespace auth {

class ReadKey {
 public:
  static constexpr const char* kStoreKey = "read_key";
  static constexpr size_t kLength = 3 + 40;  // "ab_" and lowercase hex

  ReadKey(hal::IKeyValueStore& kv, const hal::IClock& clock);

  bool exists() const { return exists_; }
  // Makes a key and replaces the one before. `out` gets it, once. False: not saved, the one before stays.
  // Only once the radio runs, for real randomness.
  bool make(hal::IRandom& random, char (&out)[kLength + 1]);
  bool remove();  // false: not erased, it still works
  bool verify(const char* key);
  // Seconds since the key was last used, -1 = not since the start.
  int32_t usedSecondsAgo() const;

  // For the reset with the BOOT button (portal/reset.h). True once none is stored.
  static bool eraseStored(hal::IKeyValueStore& kv);

 private:
  hal::IKeyValueStore& kv_;
  const hal::IClock& clock_;
  bool exists_ = false;
  bool used_ = false;
  uint64_t usedMs_ = 0;
  uint8_t hash_[util::kSha256Size] = {0};
};

// The key in "Authorization: Bearer <key>", or nullptr if the header is something else.
const char* bearerKey(const char* header);

}  // namespace auth
