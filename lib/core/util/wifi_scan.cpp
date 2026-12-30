#include "util/wifi_scan.h"

#include <cstring>
#include <initializer_list>

namespace util {

namespace {

// Which of two networks with one name asks for more.
WifiSecurity stricter(WifiSecurity a, WifiSecurity b) {
  for (const WifiSecurity s : {WifiSecurity::kPsk, WifiSecurity::kOldPsk})
    if (a == s || b == s) return s;
  return a == WifiSecurity::kOpen ? b : a;
}

// Adds one scan result to the list, which stays distinct and strongest first.
size_t addNetwork(ScanEntry* list, size_t count, size_t cap, const ScanEntry& found) {
  if (!found.ssid[0]) return count;  // hidden network
  ScanEntry e = found;
  e.ssid[kMaxSsidLength] = 0;
  for (size_t i = 0; i < count; i++) {
    if (strcmp(list[i].ssid, e.ssid) != 0) continue;
    e.security = stricter(e.security, list[i].security);
    if (e.rssi <= list[i].rssi) {
      list[i].security = e.security;
      return count;
    }
    // Stronger access point for a known name: drop the old entry, re-insert below.
    memmove(&list[i], &list[i + 1], (count - i - 1) * sizeof(ScanEntry));
    count--;
    break;
  }
  // The insertion point keeps the list sorted, strongest first and stable on ties.
  size_t pos = count;
  while (pos > 0 && list[pos - 1].rssi < e.rssi) pos--;
  if (pos >= cap) return count;
  const size_t keep = count < cap ? count : cap - 1;
  memmove(&list[pos + 1], &list[pos], (keep - pos) * sizeof(ScanEntry));
  list[pos] = e;
  return keep + 1;
}

}  // namespace

size_t pickNetworks(const ScanEntry* in, size_t n, ScanEntry* out, size_t cap) {
  size_t count = 0;
  // Twice: a protected twin may have been too weak for the list when it came by, before
  // the stronger open one.
  for (int pass = 0; pass < 2; pass++)
    for (size_t i = 0; i < n; i++) count = addNetwork(out, count, cap, in[i]);
  return count;
}

namespace {

bool isHex(char c) {
  return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F');
}

bool validPassphrase(const char* p, size_t len) {
  if (len >= 8 && len <= 63) return true;
  if (len != 64) return false;
  for (size_t i = 0; i < len; i++)
    if (!isHex(p[i])) return false;
  return true;
}

}  // namespace

CredentialCheck checkCredentials(size_t ssidLength, const char* password, size_t passwordLength,
                                 WifiSecurity security) {
  if (ssidLength == 0 || ssidLength > kMaxSsidLength) return CredentialCheck::kBadName;
  switch (security) {
    case WifiSecurity::kOther:
      if (passwordLength == 0) return CredentialCheck::kNeedPassword;
      return passwordLength <= kMaxPassphraseLength ? CredentialCheck::kOk : CredentialCheck::kBadPassword;
    case WifiSecurity::kPsk:
    case WifiSecurity::kOldPsk:
      if (passwordLength == 0) return CredentialCheck::kNeedPassword;
      break;
    case WifiSecurity::kOpen:  // the list may show a twin: a password counts all the same
    case WifiSecurity::kUnknown:
      if (passwordLength == 0) return CredentialCheck::kOk;
      break;
  }
  return validPassphrase(password, passwordLength) ? CredentialCheck::kOk : CredentialCheck::kBadPassword;
}

WifiSecurity securityOf(int authMode) {
  switch (authMode) {
    case 0:                                // OPEN
    case 9: return WifiSecurity::kOpen;    // OWE
    case 2: return WifiSecurity::kOldPsk;  // WPA_PSK
    case 3:                                // WPA2_PSK
    case 4:                                // WPA_WPA2_PSK
    case 6:                                // WPA3_PSK
    case 7:                                // WPA2_WPA3_PSK
    case 8:                                // WAPI_PSK
    case 11:                               // WPA3_EXT_PSK
    case 12: return WifiSecurity::kPsk;    // WPA3_EXT_PSK_MIXED_MODE
    default: return WifiSecurity::kOther;  // WEP, enterprise, DPP
  }
}

const char* printableName(const char* ssid, char (&out)[kMaxSsidLength + 1]) {
  size_t n = 0;
  uint8_t before = 0;
  for (; ssid[n] && n < kMaxSsidLength; n++) {
    const auto c = static_cast<uint8_t>(ssid[n]);
    const bool c1 = before == 0xC2 && c >= 0x80 && c < 0xA0;  // U+0080 to U+009F
    if (c1) out[n - 1] = '?';
    out[n] = c < 0x20 || c == 0x7F || c1 ? '?' : ssid[n];
    before = c;
  }
  out[n] = 0;
  return out;
}

int signalBars(int rssi) {
  if (rssi >= -55) return 4;
  if (rssi >= -67) return 3;
  if (rssi >= -75) return 2;
  return 1;
}

}  // namespace util
