#include "portal/saved_wifi.h"

#include <cstring>

#include "portal/reset.h"

namespace portal {

namespace {

constexpr char kSsid[] = "ssid", kPassword[] = "pass", kJoined[] = "joined";

template <size_t N>
bool copy(const char* from, char (&to)[N]) {
  const size_t n = strlen(from);
  if (n >= N) return false;
  memcpy(to, from, n + 1);
  return true;
}

}  // namespace

SavedWifi loadWifi(const hal::IKeyValueStore& kv, const char* firmwareSsid, const char* firmwarePassword) {
  SavedWifi w;
  if (!kv.getBool(kJoined, w.joined)) w.joined = false;
  if (kv.getString(kSsid, w.ssid, sizeof(w.ssid)) && w.any()) {
    if (kv.getString(kPassword, w.password, sizeof(w.password))) return w;
    w = SavedWifi();  // the mark belongs to the lost details too
  }
  if (!firmwareSsid || strcmp(firmwareSsid, "YOUR_WIFI_SSID") == 0) return SavedWifi();
  if (!copy(firmwareSsid, w.ssid) || !copy(firmwarePassword ? firmwarePassword : "", w.password) || !w.any())
    return SavedWifi();
  w.inFirmware = true;
  return w;
}

bool markJoined(hal::IKeyValueStore& kv) {
  return kv.setBool(kJoined, true);
}

bool forgetWifi(hal::IKeyValueStore& kv) {
  // A write first: details that can't be opened read as missing too.
  if (!kv.setBool(kJoined, false)) return false;
  char name[util::kMaxSsidLength + 1];
  const bool saved = kv.getString(kSsid, name, sizeof(name));
  // After a failed erase NVS says "missing", but only until the next start.
  const bool gone = kv.erase(kSsid) || !saved;
  kv.erase(kPassword);
  kv.erase(kJoined);
  return gone;
}

Start startFrom(const SavedWifi& saved, util::JoinProblem problem) {
  Start start;
  start.savedSsid = saved.ssid;
  start.savedHasPassword = saved.password[0] != 0;
  start.savedInFirmware = saved.inFirmware;
  start.problem = problem;
  return start;
}

// The mark first: after a power cut in between, details that never worked must open setup
// again, not be retried for good. The old name goes before the password changes and the new
// one comes last, so that no name is ever saved with another network's password.
bool WifiStore::saveWifi(const char* ssid, const char* password) {
  if (settings_) dropResetMark(*settings_);
  if (!kv_.setBool(kJoined, false)) return false;
  char now[util::kMaxPassphraseLength + 1];
  if (kv_.getString(kSsid, now, sizeof(now)) && !kv_.erase(kSsid)) return false;
  // Read back: a failed write of "" can't be told from a good one.
  return kv_.setString(kPassword, password) && kv_.getString(kPassword, now, sizeof(now)) &&
         strcmp(now, password) == 0 && kv_.setString(kSsid, ssid);
}

}  // namespace portal
