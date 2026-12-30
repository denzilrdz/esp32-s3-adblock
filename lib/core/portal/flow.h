#pragma once
// The Wi-Fi setup pages and what their forms do (ARCHITECTURE.md §9.1): choose a network,
// its password, the blocker's password, "Saved". src/web/portal.cpp moves the bytes and
// drives the radio; everything a phone on the open setup network can send is judged here.
//
// Each handler picks the next page and returns its HTTP status; render() writes that page.

#include <cstddef>
#include <cstdint>
#include <string_view>

#include "auth/auth.h"
#include "hal/random.h"
#include "portal/html.h"
#include "portal/search_gate.h"
#include "util/wifi_join.h"
#include "util/wifi_scan.h"

namespace portal {

// Where the chosen Wi-Fi is kept for the next start.
class ICredentialStore {
 public:
  virtual ~ICredentialStore() = default;
  virtual bool saveWifi(const char* ssid, const char* password) = 0;
};

// What this start already knows. The strings must outlive the Flow.
struct Start {
  const char* accessPoint = "";  // name of the setup network
  const char* hostname = "";     // without ".local"
  const char* savedSsid = "";    // the network that wasn't joined; "" if none is saved
  bool savedHasPassword = false;
  bool savedInFirmware = false;  // from src/secrets.h, so forgetting it doesn't help
  util::JoinProblem problem = util::JoinProblem::kNone;
  bool needsPress = false;  // after a reset: the BOOT button ends the setup (portal/reset.h)
};

// Whether a form may come from a page of this Origin (header; "" if absent). The setup
// network answers for every name, and a phone's own setup window opens the page under one of
// them, so the board is whatever the request's Host says. "null" is what some of those
// windows send.
bool formAllowed(std::string_view origin, std::string_view host);

class Flow {
 public:
  static constexpr size_t kMaxNetworks = 15;
  static constexpr uint32_t kPressWaitMs = 120000;
  // After a wait, and after a press that didn't count. A phone's page asks every 3 s, so it
  // doesn't say "press" any more when somebody else's setup starts to wait.
  static constexpr uint32_t kPressPauseMs = 10000;
  static constexpr uint32_t kSavedShownMs = 15000;  // for the phone to see "Saved"

  Flow(const Start& start, auth::PasswordStore& passwords, hal::IRandom& random, ICredentialStore& store)
      : start_(start), passwords_(passwords), random_(random), store_(store) {}

  // The networks around: everything the scan found, in any order.
  void setNetworks(const util::ScanEntry* found, size_t n) {
    count_ = util::pickNetworks(found, n, networks_, kMaxNetworks);
  }
  size_t networkCount() const { return count_; }

  int home();  // also the answer to every unknown address
  // `id`: a listed network's name in hex. `name`: one typed by hand.
  int join(std::string_view id);
  // `withoutPassword`: the form said that this joins a network without a password.
  int saveWifi(std::string_view id, std::string_view name, std::string_view password,
               bool withoutPassword = false);
  int choosePassword(std::string_view token, std::string_view first, std::string_view second);
  int searchAgain(uint32_t nowMs);
  int tryAgain();  // the saved network, as it is

  // With Start::needsPress the checked details wait here, not yet saved, for a press of the
  // button. Only one setup can wait. Whatever another one sends meanwhile, also with the
  // token (anyone can read it from the air), changes nothing but switches the button off:
  // the person at the button must not confirm somebody else's setup.
  int wait(std::string_view token);  // the page of the phone that waits
  bool waiting() const { return press_ == Press::kWaiting; }
  // A short press of the button that began at `beganMs`. Means nothing unless a setup waited then.
  void pressed(uint32_t beganMs);
  void tick(uint32_t nowMs);  // all the time, and right before each call above

  void render(Html& out) const;
  // Done: once the page is out, restart and join.
  bool finished() const {
    return page_ == Page::kSaved || (press_ == Press::kSaved && nowMs_ - sinceMs_ >= kSavedShownMs);
  }

  bool searching() const { return search_.busy(); }
  SearchGate::Step pollSearch(uint32_t nowMs) { return search_.poll(nowMs); }
  void searchFinished(bool worked, uint32_t nowMs) {
    search_.finished(nowMs);
    searchFailed_ = !worked;
  }

 private:
  enum class Page : uint8_t {
    kNetworks,
    kFailed,
    kSearching,
    kJoin,
    kPassword,
    kPress,
    kEnded,
    kBusy,
    kSaved
  };
  enum class Press : uint8_t { kNone, kWaiting, kSaved, kExpired, kFailed };

  const util::ScanEntry* find(const char* ssid) const;
  util::WifiSecurity needed() const;
  // Only an open network has the name of the saved, protected one: maybe a trap.
  bool openTwin() const;
  void renderOpenTwinHelp(Html& out) const;
  bool hasSaved() const { return start_.savedSsid[0] != 0; }
  // Without a password for the blocker a retry would end at the setup code on the console.
  bool canTryAgain() const { return hasSaved() && !passwords_.mustChange(); }
  int show(Page page, int status = 200);
  int refuse(Page page, const char* error);
  int finish(Page from);
  bool busy() const { return press_ == Press::kWaiting || press_ == Press::kSaved; }
  int showBusy(int status = 200) { return show(Page::kBusy, status); }
  bool isPendingPassword(std::string_view sent) const;
  void startPause() {
    pausing_ = true;
    pauseMs_ = nowMs_;
  }
  void endWait(Press how);
  void newToken();
  const char* step(int n) const;
  uint32_t secondsLeft() const { return (kPressWaitMs - (nowMs_ - sinceMs_) + 999) / 1000; }

  void renderNetworks(Html& out) const;
  void renderFailed(Html& out) const;
  void renderSearching(Html& out) const;
  void renderJoin(Html& out) const;
  void renderPassword(Html& out) const;
  void renderPress(Html& out) const;
  void renderEnded(Html& out) const;
  void renderBusy(Html& out) const;
  void renderSaved(Html& out) const;
  void renderList(Html& out, const char* except) const;
  void renderMore(Html& out, bool searchButton) const;

  Start start_;
  auth::PasswordStore& passwords_;
  hal::IRandom& random_;
  ICredentialStore& store_;

  util::ScanEntry networks_[kMaxNetworks];
  size_t count_ = 0;
  SearchGate search_;
  bool searchFailed_ = false;

  // The page to render.
  Page page_ = Page::kNetworks;
  const char* error_ = nullptr;  // our own words, or nullptr
  bool errorIsNote_ = false;     // nothing went wrong
  char ssid_[util::kMaxSsidLength + 1] = {};
  util::WifiSecurity security_ = util::WifiSecurity::kUnknown;
  bool typed_ = false;  // the name was, or will be, typed by hand
  bool newPassword_ = false;

  // Checked Wi-Fi details wait here for the blocker's password: closing the page halfway
  // saves nothing. Only the phone that sent them has the token, so nobody else on the open
  // setup network can slip in a password.
  char pendingSsid_[util::kMaxSsidLength + 1] = {};
  char pendingPassword_[util::kMaxPassphraseLength + 1] = {};
  char pendingNew_[auth::kMaxPasswordLength + 1] = {};  // the blocker's; "" = it has one
  char token_[33] = {};
  Press press_ = Press::kNone;
  bool contested_ = false;
  uint32_t nowMs_ = 0, sinceMs_ = 0;  // since press_ is what it is
  bool pausing_ = false;
  uint32_t pauseMs_ = 0;
};

}  // namespace portal
