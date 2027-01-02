#include "web/portal.h"

#include <DNSServer.h>
#include <WiFi.h>
#include <esp_wifi.h>
#include <lwip/sockets.h>

#include <algorithm>
#include <atomic>
#include <cerrno>
#include <functional>
#include <memory>
#include <string_view>

#include "platform/boot_button.h"
#include "platform/esp_clock.h"
#include "platform/esp_random.h"
#include "platform/hung_start.h"
#include "platform/nvs_kv_store.h"
#include "platform/ota_state.h"
#include "platform/psram.h"
#include "platform/restart_info.h"
#include "platform/status_light.h"
#include "portal/flow.h"
#include "portal/reset.h"
#include "portal/saved_wifi.h"
#include "secrets.h"
#include "util/send_deadline.h"
#include "util/wifi_join.h"
#include "util/wifi_scan.h"
#include "web/bounded_route.h"

namespace web {

namespace {

DNSServer dnsPortal;
// Last station disconnect reason (wifi_err_reason_t), set from the Wi-Fi event task.
std::atomic<uint16_t> lastDisconnectReason{0};
util::JoinWatch joinWatch;
util::JoinProblem joinProblem = util::JoinProblem::kNone;  // why connectWifi() gave up
enum class ScanDone : uint8_t { kNo, kOk, kFailed };
std::atomic<ScanDone> scanDone{ScanDone::kNo};  // set from the Wi-Fi event task

hal::IKeyValueStore& wifiKv() {
  static platform::NvsKvStore kv("wifi");
  static const bool open = kv.begin();
  if (!open) Serial.println("[ERROR] NVS: Wi-Fi details not readable");
  return kv;
}

portal::SavedWifi savedWifi() {
  return portal::loadWifi(wifiKv(), WIFI_SSID, WIFI_PASS);
}

// The same reset as in loop() while the firmware runs. Not for a new image on trial: the restart goes
// back to the previous version, whose setup may be a worse one (it is up to 0.10.0). That one
// still has the Wi-Fi details and the password, and can be reset by itself.
void resetIfBootHeld(hal::IKeyValueStore& kv) {
  if (!platform::bootButtonHeld()) return;
  if (platform::pendingVerify()) {
    Serial.println("[boot] BOOT held: back to the previous firmware, nothing was reset");
    platform::restart("BOOT button: back to the previous firmware");
  }
  if (resetAccess(kv)) platform::restart(kResetReason);
}

// delay() that notices the BOOT button: a board waiting for a network that is gone (or a
// static IP that no longer fits) has no dashboard to be reset from.
void waitOrReset(uint32_t ms, hal::IKeyValueStore& kv) {
  const uint32_t t0 = millis();
  do {
    resetIfBootHeld(kv);
    platform::statusLight().tick(true, false);  // no Wi-Fi: the light says so after 10 s
    delay(50);
  } while (millis() - t0 < ms);
}

}  // namespace

bool connectWifi(const config::StaticIp& ip, hal::IKeyValueStore& kv) {
  const portal::SavedWifi saved = savedWifi();
  if (!saved.any()) return false;
  char shown[util::kMaxSsidLength + 1];
  util::printableName(saved.ssid, shown);
  Serial.printf("WiFi: connecting to \"%s\"%s\n", shown,
                saved.inFirmware ? " (secrets.h)" : " (provisioned)");
  WiFi.mode(WIFI_STA);
  WiFi.setSleep(false);  // power save adds DNS latency
  // With a password only WPA2 or better, for every later reconnect too: an open network of
  // the same name is not joined. (Arduino's default, but this must not depend on it.)
  WiFi.setMinSecurity(WIFI_AUTH_WPA2_PSK);
  // Several access points with this name: look at all channels and take the strongest that is safe
  // enough, now and after each lost connection. The default takes the first one it hears.
  WiFi.setScanMethod(WIFI_ALL_CHANNEL_SCAN);
  WiFi.setSortMethod(WIFI_CONNECT_AP_BY_SIGNAL);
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
  util::JoinRetryPolicy policy(saved.joined);
  for (int attempt = 1;; attempt++) {
    lastDisconnectReason = 0;
    joinWatch.start();
    WiFi.begin(saved.ssid, saved.password);
    if (WiFi.getMode() & WIFI_MODE_STA) platform::radioStarted();
    const uint32_t t0 = millis(), limit = util::JoinRetryPolicy::kAttemptMs;
    while (WiFi.status() != WL_CONNECTED && millis() - t0 < limit) {
      waitOrReset(250, kv);
      Serial.print(".");
    }
    Serial.println();
    if (WiFi.status() == WL_CONNECTED) {
      // From now on a missing network is waited for, not set up again.
      if (!saved.joined) portal::markJoined(wifiKv());
      return true;
    }
    const uint16_t reason = lastDisconnectReason.load();
    joinProblem = joinWatch.problem(saved.password[0] != 0, millis());
    if (policy.onFailure() == util::JoinAction::kSetupPortal) {
      Serial.printf("WiFi: \"%s\" not joined (reason %u); opening setup\n", shown, reason);
      return false;
    }
    Serial.printf("WiFi: \"%s\" not joined (reason %u, attempt %d); retrying in %lu s\n", shown, reason,
                  attempt, static_cast<unsigned long>(policy.retryDelayMs() / 1000));
    WiFi.disconnect();
    waitOrReset(policy.retryDelayMs(), kv);
  }
}

void resetNetwork(hal::IKeyValueStore& kv) {
  // The address first: a power cut in between must not leave it for the next network.
  if (!config::useDhcp(kv)) Serial.println("[ERROR] NVS: static IP not cleared");
  if (!portal::forgetWifi(wifiKv())) Serial.println("[ERROR] NVS: Wi-Fi details not cleared");
}

bool resetAccess(hal::IKeyValueStore& kv) {
  switch (portal::resetAccess(kv, wifiKv())) {
    case portal::ResetResult::kFailed:
      Serial.println("[ERROR] BOOT held, NVS error: login and Wi-Fi stay, the keys for programs may be gone");
      return false;
    case portal::ResetResult::kUnfinished:
      Serial.println("[ERROR] BOOT held: login erased, Wi-Fi or static IP not yet; the next start retries");
      return true;
    default: Serial.println("[setup] BOOT held: Wi-Fi, static IP and dashboard login erased"); return true;
  }
}

void finishReset(hal::IKeyValueStore& kv) {
  switch (portal::finishReset(kv, wifiKv())) {
    case portal::ResetResult::kNone: return;
    case portal::ResetResult::kDone:
      Serial.println("[setup] finished the reset with the BOOT button");
      return;
    default: Serial.println("[ERROR] NVS: the reset with the BOOT button couldn't be finished");
  }
}

namespace {

// The numbers util::securityOf() knows.
static_assert(WIFI_AUTH_OPEN == 0 && WIFI_AUTH_WEP == 1 && WIFI_AUTH_WPA_PSK == 2 &&
              WIFI_AUTH_WPA2_PSK == 3 && WIFI_AUTH_WPA_WPA2_PSK == 4 && WIFI_AUTH_ENTERPRISE == 5 &&
              WIFI_AUTH_WPA3_PSK == 6 && WIFI_AUTH_WPA2_WPA3_PSK == 7 && WIFI_AUTH_WAPI_PSK == 8 &&
              WIFI_AUTH_OWE == 9 && WIFI_AUTH_WPA3_ENT_192 == 10 && WIFI_AUTH_WPA3_EXT_PSK == 11 &&
              WIFI_AUTH_WPA3_EXT_PSK_MIXED_MODE == 12 && WIFI_AUTH_DPP == 13);

util::ScanEntry entryOf(const char* ssid, int rssi, wifi_auth_mode_t mode) {
  util::ScanEntry e;
  strncpy(e.ssid, ssid, util::kMaxSsidLength);
  e.rssi = rssi;
  e.security = util::securityOf(mode);
  return e;
}

constexpr int kMaxForm = 2048;   // the longest form: two 64-character passwords, URL-encoded
constexpr size_t kPiece = 1436;  // one TCP segment
constexpr uint32_t kSendBudgetMs = 8000;
constexpr size_t kMaxScanResults = 64;

// Sends the page the flow has chosen, in pieces under one deadline: a phone that reads a
// trickle at a time must not hold the setup page for the others.
// Not sendContent(): with a client that has stopped reading, one call may take 10 s,
// which would also spoil a hold of the BOOT button.
void sendPage(WebServer& server, const portal::Flow& flow, int status, char* buffer,
              hal::IKeyValueStore& kv) {
  portal::HtmlCounter length;
  flow.render(length);
  server.sendHeader("Cache-Control", "no-store");  // the list and the reason change
  server.sendHeader("X-Frame-Options", "DENY");
  server.setContentLength(length.size());
  server.send(status, "text/html; charset=utf-8", "");
  const platform::EspClock clock;
  const int fd = server.client().fd();
  const uint64_t end = clock.monotonicMs() + kSendBudgetMs;
  const auto left = [&clock, end]() {
    const uint64_t now = clock.monotonicMs();
    return now < end ? static_cast<uint32_t>(end - now) : 0;
  };
  const auto send = [&](const char* data, size_t n) {
    return fd >= 0 && util::sendAllWithDeadline(n, left(), clock, [&](size_t off, size_t len) -> int {
                        while (const uint32_t ms = left()) {
                          resetIfBootHeld(kv);
                          fd_set writable;
                          FD_ZERO(&writable);
                          FD_SET(fd, &writable);
                          timeval wait = {0, static_cast<suseconds_t>(std::min<uint32_t>(ms, 100) * 1000)};
                          const int ready = lwip_select(fd + 1, nullptr, &writable, nullptr, &wait);
                          if (ready < 0) return -1;
                          if (ready == 0) continue;
                          const int sent = lwip_send(fd, data + off, len, MSG_DONTWAIT);
                          if (sent > 0) return sent;
                          if (errno != EAGAIN) return -1;  // the same as EWOULDBLOCK
                          delay(5);
                        }
                        return -1;
                      }).complete;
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

// Takes the results one by one: the driver's whole list would be a large copy.
void readResults(portal::Flow& flow, util::ScanEntry* found) {
  size_t count = 0;
  wifi_ap_record_t ap;
  while (count < kMaxScanResults && esp_wifi_scan_get_ap_record(&ap) == ESP_OK)
    found[count++] = entryOf(reinterpret_cast<const char*>(ap.ssid), ap.rssi, ap.authmode);
  esp_wifi_clear_ap_list();
  flow.setNetworks(found, count);
}

void driveSearch(portal::Flow& flow, util::ScanEntry* found) {
  const portal::SearchGate::Step step = flow.pollSearch(millis());
  if (step == portal::SearchGate::Step::kStart) {
    if (!found || !startSearch()) flow.searchFinished(false, millis());
    return;
  }
  const ScanDone done = scanDone.exchange(ScanDone::kNo);
  if (!flow.searching()) return;
  if (done == ScanDone::kOk) {
    readResults(flow, found);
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
                                 auth::PasswordStore& passwords, hal::IKeyValueStore& kv) {
  // The network that didn't join (wrong password, out of range), if one is saved.
  portal::SavedWifi saved = savedWifi();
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

  portal::Start start = portal::startFrom(saved, joinProblem);
  start.accessPoint = ap;
  start.hostname = hostname;
  memset(saved.password, 0, sizeof(saved.password));  // not needed any more
  platform::EspRandom random;                         // the radio is on: real entropy
  start.needsPress = portal::needsPress(kv);
  portal::WifiStore store(wifiKv(), &kv);
  // Setup mode only (this function never returns), so these are never freed.
  const std::unique_ptr<portal::Flow> flow(new portal::Flow(start, passwords, random, store));
  const std::unique_ptr<char[]> buffer(new char[kPiece]);
  const platform::LargeBuffer results = platform::makeLargeBuffer(kMaxScanResults * sizeof(util::ScanEntry));
  auto* const found = reinterpret_cast<util::ScanEntry*>(results.get());
  size_t count = 0;
  for (int i = 0; found && i < n && count < kMaxScanResults; i++)
    found[count++] = entryOf(WiFi.SSID(i).c_str(), WiFi.RSSI(i), WiFi.encryptionType(i));
  flow->setNetworks(found, count);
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
  const auto restartIfFinished = [&]() {
    if (!flow->finished()) return;
    waitOrReset(900, kv);  // the page has to arrive
    while (platform::bootButton().inProgress(millis())) waitOrReset(50, kv);
    platform::restart("Wi-Fi setup saved");
  };
  const auto send = [&](int status) {
    sendPage(server, *flow, status, buffer.get(), kv);
    restartIfFinished();
  };
  const auto route = [&](const char* uri, HTTPMethod method, std::function<void()> fn) {
    const auto handler = [&, fn]() {
      flow->tick(millis());  // reading the request may have taken seconds
      fn();
    };
    server.addHandler(new BoundedRoute(uri, method, handler, nullptr, kMaxForm));
  };
  const auto form = [&](const char* uri, std::function<int()> fn) {
    route(uri, HTTP_POST, [&, fn]() {
      const String origin = server.header("Origin"), host = server.hostHeader();
      if (portal::formAllowed(view(origin), view(host)))
        send(fn());
      else
        server.send(403, "text/plain", "Open the setup page again and use its buttons.");
    });
  };
  const char* headers[] = {"Origin"};
  server.collectHeaders(headers, 1);
  route("/join", HTTP_GET, [&]() { send(flow->join(view(arg("x")))); });
  form("/wifisave", [&]() {
    const String id = arg("x"), name = arg("s"), password = arg("p");
    return flow->saveWifi(view(id), view(name), view(password), server.hasArg("o"));
  });
  form("/password", [&]() {
    const String token = arg("k"), first = arg("n"), second = arg("r");
    return flow->choosePassword(view(token), view(first), view(second));
  });
  route("/wait", HTTP_GET, [&]() {  // the page that waits for the button asks again by itself
    const String token = arg("k");
    send(flow->wait(view(token)));
  });
  form("/scan", [&]() { return flow->searchAgain(millis()); });
  form("/retry", [&]() { return flow->tryAgain(); });
  route(nullptr, HTTP_ANY, [&]() { send(flow->home()); });  // "/" and any captive-portal probe
  server.begin();
  Serial.printf("\n[setup] No Wi-Fi. Join open network \"%s\" and a setup page pops up (or http://%s)\n", ap,
                apIP.toString().c_str());
  uint32_t t0 = millis();
  while (true) {
    flow->tick(millis());
    dnsPortal.processNextRequest();
    server.handleClient();
    driveSearch(*flow, found);
    resetIfBootHeld(kv);
    platform::statusLight().tick(true, false);
    uint32_t beganMs;
    if (platform::bootButton().takeShortPress(&beganMs)) flow->pressed(beganMs);
    restartIfFinished();
    delay(2);
    if (WiFi.softAPgetStationNum() > 0) t0 = millis();  // someone is setting it up
    // Not under a held BOOT button: the chip would start in its flashing mode.
    if (saved.any() && !flow->waiting() && millis() - t0 > 180000UL &&
        !platform::bootButton().inProgress(millis())) {
      Serial.println("[setup] retrying Wi-Fi");
      platform::restart("setup portal: retrying Wi-Fi");
    }
  }
}

}  // namespace web
