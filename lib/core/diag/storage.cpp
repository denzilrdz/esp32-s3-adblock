#include "diag/storage.h"

namespace diag {

namespace {

constexpr char kMayFormat[] = "fs_format";  // 1: once. A failed erase() reads as erased until the
                                            // next start, so it is set to 0 instead.

bool mountWithRetries(hal::IStoragePartition& flash, void (*sleep)(uint32_t ms)) {
  for (int i = 0; i < kMountTries; i++) {
    if (i) sleep(kMountRetryMs);
    if (flash.mount()) return true;
  }
  return false;
}

}  // namespace

const char* storageStateName(StorageState s) {
  switch (s) {
    case StorageState::kOk: return "ok";
    case StorageState::kUnreadable: return "unreadable";
    case StorageState::kBroken: return "broken";
  }
  return "?";
}

bool allowStorageFormat(hal::IKeyValueStore& kv) {
  return kv.setU32(kMayFormat, 1);
}

StorageStart openStorage(hal::IStoragePartition& flash, hal::IKeyValueStore& kv, void (*sleep)(uint32_t ms)) {
  StorageStart s;
  uint32_t may = 0;
  kv.getU32(kMayFormat, may);
  if (mountWithRetries(flash, sleep)) {
    s.state = StorageState::kOk;
  } else {
    if (!may && !flash.blank()) return s;
    // Unused flash is formatted even if NVS can't take the note: there is nothing to lose.
    if (!may && allowStorageFormat(kv)) may = 1;
    s.formatted = flash.format() && flash.mount();
    s.state = s.formatted ? StorageState::kOk : StorageState::kBroken;
  }
  if (may) s.cleared = kv.setU32(kMayFormat, 0);
  return s;
}

}  // namespace diag
