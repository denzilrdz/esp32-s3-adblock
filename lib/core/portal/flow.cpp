#include "portal/flow.h"

#include <cstdio>
#include <cstring>

namespace portal {

using util::CredentialCheck;
using util::WifiSecurity;

namespace {

template <size_t N>
bool copy(std::string_view from, char (&to)[N]) {
  if (from.size() >= N || from.find('\0') != std::string_view::npos) return false;
  memcpy(to, from.data(), from.size());
  to[from.size()] = 0;
  return true;
}

const char* explain(CredentialCheck check, size_t nameLength, size_t passwordLength) {
  switch (check) {
    case CredentialCheck::kOk: return nullptr;
    case CredentialCheck::kBadName:
      return nameLength == 0 ? "Enter the name of the network. Nothing was saved."
                             : "That name is too long for a Wi-Fi network. Nothing was saved.";
    case CredentialCheck::kNeedPassword: return "This network needs its password. Nothing was saved.";
    case CredentialCheck::kBadPassword: break;
  }
  return passwordLength < 8 ? "Wi-Fi passwords have at least 8 characters. Nothing was saved."
                            : "Wi-Fi passwords have 8 to 63 characters, or 64 digits 0-9 and a-f. Nothing "
                              "was saved.";
}

}  // namespace

bool formAllowed(std::string_view origin, std::string_view host) {
  if (origin.empty() || origin == "null") return true;
  constexpr std::string_view kScheme = "http://";
  if (host.empty() || origin.substr(0, kScheme.size()) != kScheme) return false;
  origin.remove_prefix(kScheme.size());
  if (origin.size() != host.size()) return false;
  const auto lower = [](char c) { return c >= 'A' && c <= 'Z' ? static_cast<char>(c - 'A' + 'a') : c; };
  for (size_t i = 0; i < host.size(); i++)
    if (lower(origin[i]) != lower(host[i])) return false;
  return true;
}

const util::ScanEntry* Flow::find(const char* ssid) const {
  for (size_t i = 0; i < count_; i++)
    if (strcmp(networks_[i].ssid, ssid) == 0) return &networks_[i];
  return nullptr;
}

// What ssid_ needs. Anyone can put up an open network with the name of a protected one, so
// the scan may ask for more than the user or the saved details do, never for less.
WifiSecurity Flow::needed() const {
  const util::ScanEntry* listed = find(ssid_);
  const WifiSecurity seen = listed ? listed->security : WifiSecurity::kUnknown;
  const bool none = seen == WifiSecurity::kOpen || seen == WifiSecurity::kUnknown;
  if (none && start_.savedHasPassword && strcmp(ssid_, start_.savedSsid) == 0) return WifiSecurity::kPsk;
  if (typed_) return none ? WifiSecurity::kUnknown : WifiSecurity::kPsk;
  return seen;
}

bool Flow::openTwin() const {
  const util::ScanEntry* listed = find(start_.savedSsid);
  return listed && listed->security == WifiSecurity::kOpen && start_.savedHasPassword;
}

int Flow::show(Page page, int status) {
  page_ = page;
  error_ = nullptr;
  errorIsNote_ = false;
  return status;
}

int Flow::refuse(Page page, const char* error) {
  show(page);
  error_ = error;
  return 400;
}

int Flow::home() {
  if (busy()) return showBusy();
  if (search_.busy()) return show(Page::kSearching);
  show(hasSaved() ? Page::kFailed : Page::kNetworks);
  if (searchFailed_) error_ = "The search didn’t work. This is the list from before.";
  return 200;
}

int Flow::join(std::string_view id) {
  if (busy()) return showBusy();
  typed_ = !parseHex(id, ssid_, sizeof(ssid_));
  if (typed_) ssid_[0] = 0;
  security_ = needed();
  return show(Page::kJoin);
}

int Flow::saveWifi(std::string_view id, std::string_view name, std::string_view password,
                   bool withoutPassword) {
  if (busy()) {
    char sent[util::kMaxSsidLength + 1];
    const bool same = (parseHex(id, sent, sizeof(sent)) ? std::string_view(sent) : name) == pendingSsid_;
    return secondForm(same && password == pendingPassword_ && !pendingNew_[0]);
  }
  join(id);
  bool plain = true;  // no zero byte, which would cut the name or password short
  if (typed_) {
    size_t shown = name.size() < util::kMaxSsidLength ? name.size() : util::kMaxSsidLength;
    while (shown < name.size() && shown > 0 && (name[shown] & 0xC0) == 0x80) shown--;  // whole letters
    plain = copy(name.substr(0, shown), ssid_);
    if (plain) security_ = needed();
  }
  if (security_ == WifiSecurity::kOpen && !password.empty()) security_ = WifiSecurity::kUnknown;
  const size_t nameLength = typed_ ? name.size() : strlen(ssid_);
  CredentialCheck check = util::checkCredentials(nameLength, password.data(), password.size(), security_);
  if (!plain)
    check = CredentialCheck::kBadName;
  else if (check == CredentialCheck::kOk && password.find('\0') != std::string_view::npos)
    check = CredentialCheck::kBadPassword;
  if (const char* error = explain(check, nameLength, password.size())) return refuse(Page::kJoin, error);
  if (password.empty() && !withoutPassword) {  // say first what that means
    typed_ = false;
    security_ = WifiSecurity::kOpen;
    return show(Page::kJoin);
  }

  copy(ssid_, pendingSsid_);
  copy(password, pendingPassword_);
  pendingNew_[0] = 0;
  newToken();
  return passwords_.canSetInitial() ? show(Page::kPassword) : finish(Page::kJoin);
}

void Flow::newToken() {
  for (size_t i = 0; i < 4; i++)
    snprintf(token_ + 8 * i, sizeof(token_) - 8 * i, "%08lx", static_cast<unsigned long>(random_.next32()));
}

int Flow::choosePassword(std::string_view token, std::string_view first, std::string_view second) {
  if (busy()) return secondForm(token == token_ && pendingNew_[0] && first == pendingNew_ && second == first);
  if (!token_[0] || token != token_ || !pendingSsid_[0]) {  // for example a page from before a restart
    show(hasSaved() ? Page::kFailed : Page::kNetworks);
    error_ = "Setup started over. Choose your Wi-Fi again.";
    return 200;
  }
  char next[auth::kMaxPasswordLength + 1];
  if (first != second) return refuse(Page::kPassword, "The two passwords aren’t the same. Type both again.");
  if (first.size() < auth::kMinPasswordLength)
    return refuse(Page::kPassword, "The password needs at least 10 characters.");
  if (first == pendingPassword_)
    return refuse(Page::kPassword, "That is your Wi-Fi password. Choose a different one.");
  if (!copy(first, next))
    return refuse(Page::kPassword, "That password is too long. Use up to 64 letters and digits.");
  constexpr const char* kUnusable = "That password can’t be used, or it couldn’t be saved. Try another one.";
  if (start_.needsPress) {
    if (auth::PasswordStore::rejectNew(next)) return refuse(Page::kPassword, kUnusable);
    const int status = finish(Page::kPassword);
    if (waiting()) copy(next, pendingNew_);
    return status;
  }
  if (!passwords_.setInitial(next, nullptr)) return refuse(Page::kPassword, kUnusable);
  newPassword_ = true;
  return finish(Page::kPassword);
}

int Flow::finish(Page from) {
  if (start_.needsPress) {
    if (press_ != Press::kNone && nowMs_ - sinceMs_ < kPressPauseMs)
      return refuse(from, "Another setup has just ended. Wait 10 seconds, then send this again.");
    press_ = Press::kWaiting;
    sinceMs_ = nowMs_;
    contested_ = false;
    return show(Page::kPress);
  }
  if (!store_.saveWifi(pendingSsid_, pendingPassword_)) {
    refuse(Page::kJoin, "The blocker couldn’t save this. Try again.");
    return 500;
  }
  copy(pendingSsid_, ssid_);
  return show(Page::kSaved);
}

int Flow::secondForm(bool same) {
  if (same) return wait(token_);
  if (waiting()) contested_ = true;
  return showBusy(409);
}

int Flow::wait(std::string_view token) {
  if (press_ == Press::kNone || token != token_) return home();
  switch (press_) {
    case Press::kWaiting: return show(Page::kPress);
    case Press::kSaved: return show(Page::kSaved);
    default: return show(Page::kEnded);
  }
}

void Flow::endWait(Press how) {
  press_ = how;
  sinceMs_ = nowMs_;
  memset(pendingPassword_, 0, sizeof(pendingPassword_));
  if (how != Press::kSaved) {
    memset(pendingNew_, 0, sizeof(pendingNew_));
    pendingSsid_[0] = 0;
  }
}

void Flow::pressed(uint32_t beganMs) {
  if (!waiting() || contested_ || static_cast<int32_t>(beganMs - sinceMs_) < 0) return;
  if ((pendingNew_[0] && !passwords_.setInitial(pendingNew_, nullptr)) ||
      !store_.saveWifi(pendingSsid_, pendingPassword_))
    return endWait(Press::kFailed);
  newPassword_ = pendingNew_[0] != 0;
  copy(pendingSsid_, ssid_);
  endWait(Press::kSaved);
}

void Flow::tick(uint32_t nowMs) {
  nowMs_ = nowMs;
  if (waiting() && nowMs_ - sinceMs_ >= kPressWaitMs) endWait(Press::kExpired);
}

const char* Flow::step(int n) const {
  static const char* const kSteps[2][3] = {{"Step 1 of 2", "Step 2 of 2", ""},
                                           {"Step 1 of 3", "Step 2 of 3", "Step 3 of 3"}};
  const int all = 1 + passwords_.canSetInitial() + start_.needsPress;
  return all == 1 ? nullptr : kSteps[all - 2][n - 1];
}

int Flow::searchAgain(uint32_t nowMs) {
  if (busy()) return showBusy();
  if (search_.request(nowMs)) {
    searchFailed_ = false;
    return show(Page::kSearching);
  }
  home();
  error_ = "The blocker searched a moment ago. Wait a few seconds before you search again.";
  errorIsNote_ = true;
  return 200;
}

int Flow::tryAgain() {
  if (busy()) return showBusy();
  if (!canTryAgain()) return home();
  copy(start_.savedSsid, ssid_);
  return show(Page::kSaved);
}

}  // namespace portal
