#include "portal/reset.h"

#include "auth/auth.h"
#include "config/static_ip.h"
#include "portal/saved_wifi.h"

namespace portal {

namespace {

constexpr char kMark[] = "reset_begun";

ResetResult carryOut(hal::IKeyValueStore& kv, hal::IKeyValueStore& wifi) {
  if (!auth::PasswordStore::eraseStored(kv)) {
    kv.erase(kMark);
    return ResetResult::kFailed;
  }
  const bool dhcp = config::useDhcp(kv);
  if (!forgetWifi(wifi) || !dhcp) return ResetResult::kUnfinished;
  kv.erase(kMark);
  return ResetResult::kDone;
}

}  // namespace

ResetResult resetAccess(hal::IKeyValueStore& kv, hal::IKeyValueStore& wifi) {
  if (!kv.setU32(kMark, auth::PasswordStore::storedId(kv))) return ResetResult::kFailed;
  return carryOut(kv, wifi);
}

ResetResult finishReset(hal::IKeyValueStore& kv, hal::IKeyValueStore& wifi) {
  uint32_t meant = 0;
  if (!kv.getU32(kMark, meant)) return ResetResult::kNone;
  const uint32_t stored = auth::PasswordStore::storedId(kv);
  if (stored != 0 && stored != meant) {
    kv.erase(kMark);
    return ResetResult::kNone;
  }
  return carryOut(kv, wifi);
}

}  // namespace portal
