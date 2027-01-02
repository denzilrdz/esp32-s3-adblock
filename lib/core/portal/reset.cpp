#include "portal/reset.h"

#include "auth/auth.h"
#include "auth/random_key.h"
#include "config/static_ip.h"
#include "portal/saved_wifi.h"

namespace portal {

namespace {

constexpr char kMark[] = "reset_begun", kPress[] = "setup_press";

ResetResult carryOut(hal::IKeyValueStore& kv, hal::IKeyValueStore& wifi, bool passwordGone) {
  bool before = false;  // needed already: an earlier reset whose setup isn't finished
  kv.getBool(kPress, before);
  const bool marked = before || kv.setBool(kPress, true);
  // The keys for other programs before the password: a setup network that opens has none of them behind it.
  const bool readGone = auth::ReadKey::eraseStored(kv), pauseGone = auth::PauseKey::eraseStored(kv);
  const bool keysGone = readGone && pauseGone;
  if (!passwordGone && (!keysGone || !auth::PasswordStore::eraseStored(kv))) {
    kv.erase(kMark);
    if (!before) kv.erase(kPress);
    return ResetResult::kFailed;
  }
  const bool dhcp = config::useDhcp(kv);
  if (!forgetWifi(wifi) || !dhcp || !marked || !keysGone) return ResetResult::kUnfinished;
  kv.erase(kMark);
  return ResetResult::kDone;
}

}  // namespace

ResetResult resetAccess(hal::IKeyValueStore& kv, hal::IKeyValueStore& wifi) {
  if (!kv.setU32(kMark, auth::PasswordStore::storedId(kv))) return ResetResult::kFailed;
  return carryOut(kv, wifi, false);
}

ResetResult finishReset(hal::IKeyValueStore& kv, hal::IKeyValueStore& wifi) {
  uint32_t meant = 0;
  if (!kv.getU32(kMark, meant)) return ResetResult::kNone;
  const uint32_t stored = auth::PasswordStore::storedId(kv);
  if (stored != 0 && stored != meant) {
    kv.erase(kMark);
    return ResetResult::kNone;
  }
  return carryOut(kv, wifi, stored == 0);  // read before anything was erased: it is right
}

bool needsPress(const hal::IKeyValueStore& kv) {
  bool press = false;
  uint32_t begun;
  return (kv.getBool(kPress, press) && press) || kv.getU32(kMark, begun);
}

bool setupDone(hal::IKeyValueStore& kv) {
  bool press = false;
  return !kv.getBool(kPress, press) || !press || kv.setBool(kPress, false);
}

void dropResetMark(hal::IKeyValueStore& kv) {
  uint32_t begun;
  if (kv.getU32(kMark, begun) && kv.setBool(kPress, true)) kv.erase(kMark);
}

}  // namespace portal
