#pragma once
// The Wi-Fi details the board starts with: saved by the setup pages (NVS namespace "wifi":
// ssid, pass, joined) or compiled in from src/secrets.h. The rule behind all of it: a name
// is never used without the password that belongs to it, because without one the board would
// join any open network of that name.

#include "hal/kv_store.h"
#include "portal/flow.h"
#include "util/wifi_join.h"
#include "util/wifi_scan.h"

namespace portal {

struct SavedWifi {
  char ssid[util::kMaxSsidLength + 1] = {};
  char password[util::kMaxPassphraseLength + 1] = {};  // "" = an open network
  bool joined = false;                                 // these details have worked before
  bool inFirmware = false;                             // from src/secrets.h

  bool any() const { return ssid[0] != 0; }
};

// Saved details first. A saved name whose password is missing or unreadable doesn't count.
SavedWifi loadWifi(const hal::IKeyValueStore& kv, const char* firmwareSsid, const char* firmwarePassword);
bool markJoined(hal::IKeyValueStore& kv);
// True once the name is gone, which is what counts.
bool forgetWifi(hal::IKeyValueStore& kv);

// For the setup pages. `saved` must outlive the Flow.
Start startFrom(const SavedWifi& saved, util::JoinProblem problem);

class WifiStore final : public ICredentialStore {
 public:
  explicit WifiStore(hal::IKeyValueStore& kv) : kv_(kv) {}
  bool saveWifi(const char* ssid, const char* password) override;

 private:
  hal::IKeyValueStore& kv_;
};

}  // namespace portal
