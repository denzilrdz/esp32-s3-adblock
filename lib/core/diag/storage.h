#pragma once
// Mounting the file system at boot (ARCHITECTURE.md §8.5). It holds the owner's rules, bans,
// rewrites, blocklist and hourly totals, so a failed mount must not erase it: that can be a
// passing fault. Only two things allow it:
//  - the partition was never used (first flash), or
//  - the owner asked for it (POST /api/storage/reset).
// Either way it is mounted first: storage that works is never formatted.
//
// The permission is one number in NVS, written before the format and taken back after it, so
// a power cut in between formats again at the next start instead of leaving a new board with
// half a file system that nobody may touch.

#include <cstdint>

#include "hal/kv_store.h"
#include "hal/storage.h"

namespace diag {

enum class StorageState : uint8_t {
  kOk,
  kUnreadable,  // can't be mounted; nothing on it was changed
  kBroken,      // formatting it failed: probably the flash itself
};
const char* storageStateName(StorageState s);  // "ok", "unreadable", "broken"

struct StorageStart {
  StorageState state = StorageState::kUnreadable;
  bool formatted = false;  // now, and it is empty
  bool cleared = true;     // false: the permission could not be taken back (NVS)
};

constexpr int kMountTries = 3;
constexpr uint32_t kMountRetryMs = 300;

// Once per boot, after NVS and before anything reads a file.
StorageStart openStorage(hal::IStoragePartition& flash, hal::IKeyValueStore& kv, void (*sleep)(uint32_t ms));

// The owner wants to start empty: takes effect at the next start, if the storage still can't be
// mounted then. False if NVS failed: nothing changed.
bool allowStorageFormat(hal::IKeyValueStore& kv);

}  // namespace diag
