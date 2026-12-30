#include "web/portal.h"

#include <DNSServer.h>
#include <Preferences.h>
#include <WiFi.h>
#include <esp_wifi.h>

#include <atomic>
#include <functional>
#include <memory>
#include <string_view>

#include "platform/boot_button.h"
#include "platform/esp_random.h"
#include "platform/hung_start.h"
#include "platform/restart_info.h"
#include "portal/flow.h"
#include "secrets.h"
#include "util/wifi_join.h"
#include "util/wifi_scan.h"
#include "web/bounded_route.h"

namespace web {

namespace {

Preferences prefs;
DNSServer dnsPortal;
// Last station disconnect reason (wifi_err_reason_t), set from the Wi-Fi event task.
std::atomic<uint16_t> lastDisconnectReason{0};
util::JoinWatch joinWatch;
util::JoinProblem joinProblem = util::JoinProblem::kNone;  // why connectWifi() gave up
enum class ScanDone : uint8_t { kNo, kOk, kFailed };
std::atomic<ScanDone> scanDone{ScanDone::kNo};  // set from the Wi-Fi event task

bool secretsConfigured() {
  return WIFI_SSID && *WIFI_SSID && strcmp(WIFI_SSID, "YOUR_WIFI_SSID") != 0;
}

bool hasCredentials() {
  prefs.begin("wifi", true);
  const bool nvs = prefs.getString("ssid", "").length() > 0;
  prefs.end();
  return nvs || secretsConfigured();
}

// delay() that notices the BOOT button: a board waiting for a network that is gone (or a
// static IP that no longer fits) has no dashboard to be reset from.
void waitOrReset(uint32_t ms, hal::IKeyValueStore& kv) {
  const uint32_t t0 = millis();
  do {
    if (platform::bootButtonHeld()) {
      resetNetwork(kv);
      platform::restart("BOOT held: network settings cleared");
    }
    delay(50);
  } while (millis() - t0 < ms);
}

}  // namespace

bool connectWifi(const config::StaticIp& ip, hal::IKeyValueStore& kv) {
  prefs.begin("wifi", true);
  const String ss = prefs.getString("ssid", "");
  const String pw = prefs.getString("pass", "");
  const bool joinedBefore = prefs.getBool("joined", false);
  prefs.end();
  const char* ssid = ss.length() ? ss.c_str() : WIFI_SSID;
  const char* pass = ss.length() ? pw.c_str() : WIFI_PASS;
  if (!ssid || !*ssid || (!ss.length() && !secretsConfigured())) return false;  // unconfigured
  Serial.printf("WiFi: connecting to \"%s\"%s\n", ssid, ss.length() ? " (provisioned)" : " (secrets.h)");
  WiFi.mode(WIFI_STA);
  WiFi.setSleep(false);  // power save adds DNS latency
  if (ip.enabled) {
    IPAddress addr, mask, gateway;
    // The resolver is our own DNS service, as with DHCP (pointResolverToSelf()).
    if (addr.fromString(ip.address) && mask.fromString(ip.mask) && gateway.fromString(ip.gateway) &&
        WiFi.config(addr, gateway, mask, IPAddress(127, 0, 0, 1)))
      Serial.printf("WiFi: static IP %s, gateway %s\n", ip.address, ip.gateway);
    else
      Serial.println("[ERROR] static IP not applied; using DHCP");
  }
  WiFi.onEvent(
      [](arduino_event_id_t, arduino_event_info_t info) {
        lastDisconnectReason = info.wifi_sta_disconnected.reason;
        joinWatch.onDisconnected(info.wifi_sta_disconnected.reason);
      },
      ARDUINO_EVENT_WIFI_STA_DISCONNECTED);
  WiFi.onEvent([](arduino_event_id_t, arduino_event_info_t) { joinWatch.onAssociated(millis()); },
               ARDUINO_EVENT_WIFI_STA_CONNECTED);
  util::JoinRetryPolicy policy(joinedBefore);
  for (int attempt = 1;; attempt++) {
    lastDisconnectReason = 0;
    joinWatch.start();
    WiFi.begin(ssid, pass);
    if (WiFi.getMode() & WIFI_MODE_STA) platform::radioStarted();
    const uint32_t t0 = millis(), limit = util::JoinRetryPolicy::kAttemptMs;
    while (WiFi.status() != WL_CONNECTED && millis() - t0 < limit) {
      waitOrReset(250, kv);
      Serial.print(".");
    }
    Serial.println();
    if (WiFi.status() == WL_CONNECTED) {
      if (!joinedBefore) {  // from now on a missing network is waited for, not set up again
        prefs.begin("wifi", false);
        prefs.putBool("joined", true);
        prefs.end();
      }
      return true;
    }
    const uint16_t reason = lastDisconnectReason.load();
    joinProblem = joinWatch.problem(*pass != 0, millis());
    if (policy.onFailure() == util::JoinAction::kSetupPortal) {
      Serial.printf("WiFi: \"%s\" not joined (reason %u); opening setup\n", ssid, reason);
      return false;
    }
    Serial.printf("WiFi: \"%s\" not joined (reason %u, attempt %d); retrying in %lu s\n", ssid, reason,
                  attempt, static_cast<unsigned long>(policy.retryDelayMs() / 1000));
    WiFi.disconnect();
    waitOrReset(policy.retryDelayMs(), kv);
  }
}

void resetNetwork(hal::IKeyValueStore& kv) {
  // The address first: a power cut in between must not leave it for the next network.
  if (!config::useDhcp(kv)) Serial.println("[ERROR] NVS: static IP not cleared");
  prefs.begin("wifi", false);
  prefs.clear();
  prefs.end();
}

namespace {

util::WifiSecurity securityOf(wifi_auth_mode_t mode) {
  switch (mode) {
    case WIFI_AUTH_OPEN:
    case WIFI_AUTH_OWE: return util::WifiSecurity::kOpen;
    case WIFI_AUTH_WPA_PSK:
    case WIFI_AUTH_WPA2_PSK:
    case WIFI_AUTH_WPA_WPA2_PSK:
    case WIFI_AUTH_WPA3_PSK:
    case WIFI_AUTH_WPA2_WPA3_PSK:
    case WIFI_AUTH_WAPI_PSK:
    case WIFI_AUTH_WPA3_EXT_PSK:
    case WIFI_AUTH_WPA3_EXT_PSK_MIXED_MODE: return util::WifiSecurity::kPsk;
    default: return util::WifiSecurity::kOther;  // WEP, enterprise, DPP
  }
}

util::ScanEntry entryOf(const char* ssid, int rssi, wifi_auth_mode_t mode) {
  util::ScanEntry e;
  strncpy(e.ssid, ssid, util::kMaxSsidLength);
  e.rssi = rssi;
  e.security = securityOf(mode);
  return e;
}

class WifiStore final : public portal::ICredentialStore {
 public:
  // The marker first: after a power cut in between, details that never worked must open
  // setup again, not be retried for good.
  bool saveWifi(const char* ssid, const char* password) override {
    if (!prefs.begin("wifi", false)) return false;
    const bool ok = prefs.putBool("joined", false) == 1 && prefs.putString("ssid", ssid) == strlen(ssid) &&
                    prefs.putString("pass", password) == strlen(password);
    prefs.end();
    return ok;
  }
};

constexpr int kMaxForm = 2048;   // the longest form: two 64-character passwords, URL-encoded
constexpr size_t kPiece = 1436;  // one TCP segment
constexpr uint32_t kSendBudgetMs = 8000;
constexpr int kMaxScanResults = 64;

// Sends the page the flow has chosen, in pieces under one deadline: a phone that reads a
// trickle at a time must not hold the setup page for the others.
void sendPage(WebServer& server, const portal::Flow& flow, int status, char* buffer) {
  portal::HtmlCounter length;
  flow.render(length);
  server.sendHeader("Cache-Control", "no-store");  // the list and the reason change
  server.setContentLength(length.size());
  server.send(status, "text/html; charset=utf-8", "");
  const uint32_t t0 = millis();
  const auto send = [&server, t0](const char* data, size_t n) {
    if (millis() - t0 > kSendBudgetMs || !server.client().connected()) return false;
    server.sendContent(data, n);
    return true;
  };
  portal::HtmlPieces<decltype(send)> pieces(buffer, kPiece, send);
  flow.render(pieces);
  if (!pieces.finish()) server.client().stop();
}

// One search while the setup network stays up. The radio goes back to that network's
// channel for 100 ms after each of the 14 channels, so that a phone can stay connected.
bool startSearch() {
  scanDone = ScanDone::kNo;
  if (!WiFi.mode(WIFI_AP_STA)) return false;  // stays that way until the restart
  wifi_scan_config_t cfg = {};
  cfg.scan_type = WIFI_SCAN_TYPE_ACTIVE;
  cfg.scan_time.active.max = 120;
  cfg.scan_time.passive = 120;
  cfg.home_chan_dwell_time = 100;
  const esp_err_t err = esp_wifi_scan_start(&cfg, false);
  if (err != ESP_OK) Serial.printf("[setup] Wi-Fi scan not started: %s\n", esp_err_to_name(err));
  return err == ESP_OK;
}

// Takes the results one by one: the driver's list can be larger than what is shown.
void readResults(portal::Flow& flow) {
  flow.clearNetworks();
  wifi_ap_record_t ap;
  for (int i = 0; i < kMaxScanResults && esp_wifi_scan_get_ap_record(&ap) == ESP_OK; i++)
    flow.addNetwork(entryOf(reinterpret_cast<const char*>(ap.ssid), ap.rssi, ap.authmode));
  esp_wifi_clear_ap_list();
}

void driveSearch(portal::Flow& flow) {
  const portal::SearchGate::Step step = flow.pollSearch(millis());
  if (step == portal::SearchGate::Step::kStart) {
    if (!startSearch()) flow.searchFinished(false, millis());
    return;
  }
  const ScanDone done = scanDone.exchange(ScanDone::kNo);
  if (!flow.searching()) return;
  if (done == ScanDone::kOk) {
    readResults(flow);
  } else if (done == ScanDone::kFailed || step == portal::SearchGate::Step::kGiveUp) {
    esp_wifi_scan_stop();
    esp_wifi_clear_ap_list();
  } else {
    return;
  }
  flow.searchFinished(done == ScanDone::kOk, millis());
  Serial.printf("[setup] Wi-Fi scan %s: %u in the list\n", done == ScanDone::kOk ? "done" : "failed",
                static_cast<unsigned>(flow.networkCount()));
}

}  // namespace

[[noreturn]] void runSetupPortal(WebServer& server, const char* apPrefix, const char* hostname,
                                 auth::PasswordStore& passwords) {
  // The network that didn't join (wrong password, out of range), if one is saved.
  String savedSsid, savedPass;
  const bool configured = hasCredentials();
  if (configured) {
    prefs.begin("wifi", true);
    savedSsid = prefs.getString("ssid", "");
    savedPass = prefs.getString("pass", "");
    prefs.end();
    if (!savedSsid.length()) {
      savedSsid = WIFI_SSID;
      savedPass = WIFI_PASS;
    }
  }
  uint8_t mac[6];
  // Scan while still in STA mode. After a failed join the station is still retrying the
  // saved network, and a scan then fails (returns < 0) and the list came up empty
  // (found on hardware): stop the attempt first, and retry a failed scan.
  WiFi.setAutoReconnect(false);
  WiFi.disconnect();
  if (WiFi.mode(WIFI_STA)) platform::radioStarted();
  int n = WiFi.scanNetworks();
  for (int attempt = 1; n < 0 && attempt < 3; attempt++) {
    delay(500);
    n = WiFi.scanNetworks();
  }
  Serial.printf("[setup] Wi-Fi scan: %d network%s\n", n < 0 ? 0 : n, n == 1 ? "" : "s");
  WiFi.macAddress(mac);
  char ap[32];
  snprintf(ap, sizeof(ap), "%s-%02X%02X", apPrefix, mac[4], mac[5]);

  portal::Start start;
  start.accessPoint = ap;
  start.hostname = hostname;
  start.savedSsid = savedSsid.c_str();
  start.savedHasPassword = savedPass.length() > 0;
  start.problem = joinProblem;
  savedPass = "";
  platform::EspRandom random;  // the radio is on: real entropy
  WifiStore store;
  // Setup mode only (this function never returns), so these are never freed.
  const std::unique_ptr<portal::Flow> flow(new portal::Flow(start, passwords, random, store));
  const std::unique_ptr<char[]> buffer(new char[kPiece]);
  for (int i = 0; i < n && i < kMaxScanResults; i++)
    flow->addNetwork(entryOf(WiFi.SSID(i).c_str(), WiFi.RSSI(i), WiFi.encryptionType(i)));
  WiFi.scanDelete();
  WiFi.onEvent(
      [](arduino_event_id_t, arduino_event_info_t info) {
        scanDone = info.wifi_scan_done.status == 0 ? ScanDone::kOk : ScanDone::kFailed;
      },
      ARDUINO_EVENT_WIFI_SCAN_DONE);

  if (WiFi.mode(WIFI_AP)) platform::radioStarted();
  WiFi.softAP(ap);
  const IPAddress apIP = WiFi.softAPIP();
  dnsPortal.start(53, "*", apIP);  // catch-all -> phones pop the captive portal

  const auto arg = [&server](const char* name) { return server.arg(name); };
  const auto view = [](const String& s) { return std::string_view(s.c_str(), s.length()); };
  const auto send = [&](int status) {
    sendPage(server, *flow, status, buffer.get());
    if (!flow->finished()) return;
    delay(900);  // the page has to arrive
    platform::restart("Wi-Fi setup saved");
  };
  const auto route = [&server](const char* uri, HTTPMethod method, std::function<void()> fn) {
    server.addHandler(new BoundedRoute(uri, method, std::move(fn), nullptr, kMaxForm));
  };
  route("/join", HTTP_GET, [&]() { send(flow->join(view(arg("x")))); });
  route("/wifisave", HTTP_POST, [&]() {
    const String id = arg("x"), name = arg("s"), password = arg("p");
    send(flow->saveWifi(view(id), view(name), view(password)));
  });
  route("/password", HTTP_POST, [&]() {
    const String token = arg("k"), first = arg("n"), second = arg("r");
    send(flow->choosePassword(view(token), view(first), view(second)));
  });
  route("/scan", HTTP_POST, [&]() { send(flow->searchAgain(millis())); });
  route("/retry", HTTP_POST, [&]() { send(flow->tryAgain()); });
  route(nullptr, HTTP_ANY, [&]() { send(flow->home()); });  // "/" and any captive-portal probe
  server.begin();
  Serial.printf("\n[setup] No Wi-Fi. Join open network \"%s\" and a setup page pops up (or http://%s)\n", ap,
                apIP.toString().c_str());
  uint32_t t0 = millis();
  while (true) {
    dnsPortal.processNextRequest();
    server.handleClient();
    driveSearch(*flow);
    delay(2);
    if (WiFi.softAPgetStationNum() > 0) t0 = millis();  // someone is setting it up
    if (configured && millis() - t0 > 180000UL) {
      Serial.println("[setup] retrying Wi-Fi");
      platform::restart("setup portal: retrying Wi-Fi");
    }
  }
}

}  // namespace web
