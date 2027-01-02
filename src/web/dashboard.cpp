#include "web/dashboard.h"

#include <LittleFS.h>
#include <Update.h>
#include <WiFi.h>
#include <esp_wifi.h>
#include <mbedtls/base64.h>

#include <lwip/sockets.h>

#include <cmath>
#include <ctime>

#include "diag/health.h"
#include "page_gz.h"  // generated from web/page/ (tools/embed_page.py)
#include "platform/arp_probe.h"
#include "platform/restart_info.h"
#include "platform/signature_check.h"
#include "platform/watchdog.h"
#include "rules/rules_json.h"
#include "util/civil_time.h"
#include "util/compact_json.h"
#include "util/net.h"
#include "util/send_deadline.h"
#include "web/portal.h"

namespace web {

using hal::LogLevel;

namespace {

constexpr const char* kTag = "web";
constexpr const char* kCsrfHeader = "X-Requested-With";
constexpr const char* kCsrfValue = "adblock";
constexpr const char* kUploadTmp = update::Paths{}.upload;
constexpr const char* kSessionCookie = "ab_session";
constexpr size_t kPageSendPiece = 1436;  // one TCP segment
constexpr uint32_t kPageSendBudgetMs = 20000;
constexpr const char* kNotSaved = "not saved: storage is full or failing";  // with 507
constexpr const char* kNotExported =
    "not exported: the storage can't be read, so your rules, bans, device names, rewrites and "
    "profiles would be missing. Unplug the blocker for a few seconds, then try again";
constexpr const char* kUploadTooSlow = "the upload took longer than 5 minutes; nothing changed";
constexpr const char* kDevicesNotLoaded =  // bans or names, with 507
    "not saved: the saved list can't be read completely; restart the device, or start again with what "
    "could be read";
constexpr const char* kNotLoaded =
    "not saved: the list on flash can't be read; restart the device, or import a settings file";  // with 507

// The same for the timed allow rules, which no import replaces.
constexpr const char* kTimedNotAdded =
    "not saved: the timed allow rules on flash can't be read; "
    "choose \"Try again\" on the Blocking page, or allow the name for good";
constexpr const char* kTimedNotRemoved =
    "not removed: it may be a timed allow rule, and those can't be read from flash; "
    "choose \"Try again\" on the Blocking page";

// Where the dashboard's "Check for updates" looks for update.json and the firmware
// (published to GitHub Pages by release.yml: Pages sends CORS headers, release
// downloads don't). Forks: point this at their own Pages site.
#ifndef UPDATE_BASE_URL
#define UPDATE_BASE_URL "https://denzilrdz.github.io/esp32-s3-adblock/"
#endif

}  // namespace

const char* updateBaseUrl() {
  return UPDATE_BASE_URL;
}

namespace {

// The dashboard page runs only the scripts it was built with (by hash), plus the one file they
// load ('strict-dynamic'; a <script> in the markup still can't run), and may only fetch from the
// device itself, the update site and the one-time names of "Is it working?" below `checkZone`
// (ARCHITECTURE.md §5.10; a fork has another one, "" = none).
String pageCsp(const char* checkZone) {
  String csp = "default-src 'none'; script-src ";
  csp += kPageScriptSources;
  csp += " 'strict-dynamic'; style-src 'unsafe-inline'; img-src data:; font-src 'self'; connect-src 'self'";
  char origin[96];
  if (auth::urlOrigin(UPDATE_BASE_URL, origin, sizeof(origin))) {
    csp += ' ';
    csp += origin;
  }
  if (*checkZone) {
    csp += " http://*.";
    csp += checkZone;
  }
  csp += "; frame-ancestors 'none'; base-uri 'none'; form-action 'self'; object-src 'none'";
  return csp;
}

util::JsonQuoted q(const char* s) {
  return {s, strlen(s)};
}

util::JsonQuoted q(const String& s) {
  return {s.c_str() ? s.c_str() : "", s.length()};
}
const char* b(bool v) {
  return v ? "true" : "false";
}

using DashboardJson = util::CompactJson<String>;

// These fields are unchanged during routine stats polling. Share the serializers
// so the settings-only and legacy combined views cannot drift.
void writeRestart(DashboardJson& j, const diag::RestartInfo* restart) {
  if (restart) {
    const diag::RestartInfo& r = *restart;
    char why[160];
    diag::describe(r, why, sizeof(why));
    j << ",\"restart\":{\"cause\":" << q(diag::resetCauseName(r.cause)) << ",\"summary\":" << q(why)
      << ",\"crash\":";
    if (r.crash.present) {
      char bt[200];
      diag::formatBacktrace(r.crash, bt, sizeof(bt));
      j << "{\"thisBoot\":" << b(r.crashThisBoot()) << ",\"task\":" << q(r.crash.task)
        << ",\"reason\":" << q(r.crash.reason) << ",\"backtrace\":" << q(bt)
        << ",\"corrupted\":" << b(r.crash.corrupted) << ",\"elf\":" << q(r.crash.elfSha) << "}";
    } else {
      j << "null";
    }
    j << "}";
  }
}

void writeBlocklistSettings(DashboardJson& j, const app::BlocklistStatus& bl) {
  char hhmm[8];
  snprintf(hhmm, sizeof(hhmm), "%02u:%02u", bl.hour, bl.minute);
  j << "\"url\":" << q(bl.url) << ",\"time\":" << q(hhmm);
}

void writeRulesState(DashboardJson& j, const rules::RuleProblems& p) {
  j << ",\"rulesState\":{\"skipped\":" << b(p.skipped) << ",\"blockIncomplete\":" << b(p.blockIncomplete)
    << ",\"allowIncomplete\":" << b(p.allowIncomplete) << ",\"timedIncomplete\":" << b(p.timedIncomplete)
    << ",\"stale\":" << b(p.stale) << "}";
}

String formatTime(int64_t unixSeconds) {
  if (unixSeconds <= 0) return "never";
  const time_t t = static_cast<time_t>(unixSeconds);
  struct tm tmv;
  localtime_r(&t, &tmv);
  char buf[24];
  strftime(buf, sizeof(buf), "%Y-%m-%d %H:%M", &tmv);
  return buf;
}

// Parses "Authorization: Basic base64(user:pass)".
bool parseBasicAuth(const String& header, String& user, String& pass) {
  if (!header.startsWith("Basic ")) return false;
  const String enc = header.substring(6);
  unsigned char out[192];
  size_t len = 0;
  if (enc.length() > 250 ||
      mbedtls_base64_decode(out, sizeof(out) - 1, &len, reinterpret_cast<const unsigned char*>(enc.c_str()),
                            enc.length()) != 0)
    return false;
  out[len] = 0;
  const char* colon = strchr(reinterpret_cast<const char*>(out), ':');
  if (!colon) return false;
  user = String(reinterpret_cast<const char*>(out)).substring(0, colon - reinterpret_cast<const char*>(out));
  pass = String(colon + 1);
  return true;
}

}  // namespace

// The page (gzipped, still several TCP send buffers) and settings exports go out in pieces under
// one deadline: a client reading a trickle at a time would otherwise hold the single web
// task for hours (each byte sent resets NetworkClient's retry count). Normal clients
// take well under a second; a cut-off page just reloads.
template <typename Write>
void Dashboard::sendPieces(size_t len, const char* type, Write write) {
  WebServer& s = *ctx_.server;
  const String peer = s.client().remoteIP().toString();  // before the client can go away
  s.setContentLength(len);
  s.send(200, type, "");
  const util::SendResult r =
      util::sendWithDeadline(len, kPageSendPiece, kPageSendBudgetMs, *ctx_.clock, [&](size_t off, size_t n) {
        write(off, n);
        if (ctx_.alive) ctx_.alive();
        return s.client().connected();
      });
  if (!r.complete) {
    ctx_.log->log(LogLevel::kWarn, kTag, "send to %s cut off after %u of %u bytes (slow client)",
                  peer.c_str(), static_cast<unsigned>(r.sent), static_cast<unsigned>(len));
    s.client().stop();
  }
}

void Dashboard::sendBody(const char* data, size_t len, const char* type, bool progmem) {
  sendPieces(len, type, [&](size_t off, size_t n) {
    if (progmem)
      ctx_.server->sendContent_P(data + off, n);
    else
      ctx_.server->sendContent(data + off, n);
  });
}

// The rules can be 0.5 MB: made while they are sent, so that the page can show and remove
// them however little memory is left.
void Dashboard::sendWithRules(const String& json) {
  const platform::LargeBuffer piece = platform::makeLargeBuffer(kPageSendPiece);
  util::Block<rules::TimedAllowView> timed(platform::kLargeMemory);
  if (!piece || !ctx_.blocklist->timedAllows(timed)) {
    sendText(503, "not enough memory for dashboard JSON");
    return;
  }
  constexpr const char kKey[] = ",\"rules\":";
  constexpr size_t kKeyLen = sizeof(kKey) - 1;
  const size_t head = json.length();
  rules::RulesJson rules(ctx_.blocklist->rules(false), ctx_.blocklist->rules(true), std::move(timed));
  sendPieces(head + kKeyLen + rules.size() + 1, "application/json", [&](size_t off, size_t n) {
    char* out = reinterpret_cast<char*>(piece.get());
    size_t have = 0;
    for (; have < n && off + have < head + kKeyLen; have++) {
      const size_t at = off + have;
      out[have] = at < head ? json[at] : kKey[at - head];
    }
    have += rules.read(out + have, n - have);
    if (have < n) out[have] = '}';
    ctx_.server->sendContent(out, n);
  });
}

bool Dashboard::mayRestart() {
  if (!ctx_.health || ctx_.health->restartAllowed()) return true;
  sendText(409, kBeingChecked);
  return false;
}

bool Dashboard::mayEdit() {
  if (!ctx_.follow || !ctx_.follow->locked()) return true;
  sendText(409, follow::kLocked);
  return false;
}

bool Dashboard::startAgain(const std::function<bool()>& start) {
  if (!ctx_.follow) {
    start();
    return true;
  }
  if (ctx_.follow->startAgain(start)) return true;
  sendText(507, kNotSaved);
  return false;
}

void Dashboard::saveAndRestart(const char* why) {
  if (ctx_.beforeRestart) ctx_.beforeRestart();
  delay(500);
  platform::restart(why);
}

void Dashboard::uploadProgress() {
  platform::feedWatchdog();  // skipped while the web task is off the hardware watchdog
  if (ctx_.alive) ctx_.alive();
}

template <typename Write>
size_t Dashboard::pacedWrite(Write write) {
  return pacer_.run(*ctx_.clock, write, [this](uint32_t ms) {
    vTaskDelay(pdMS_TO_TICKS(ms));  // really blocks: this task otherwise busy-waits (main.cpp)
    uploadProgress();
  });
}

// For files whose name changes with their content. No other site may load them: that would tell it
// which firmware runs here.
void Dashboard::sendVersionedHeaders() {
  ctx_.server->sendHeader("Cache-Control", "public, max-age=31536000, immutable");
  ctx_.server->sendHeader("Cross-Origin-Resource-Policy", "same-origin");
  ctx_.server->sendHeader("X-Content-Type-Options", "nosniff");
}

void Dashboard::sendText(int code, const String& text) {
  ctx_.server->send(code, "text/plain", text);
}

Dashboard::Check Dashboard::postChecks() {
  WebServer& s = *ctx_.server;
  if (s.method() != HTTP_POST) return {false, 405, "use POST"};
  if (s.header(kCsrfHeader) != kCsrfValue) return {false, 403, "missing X-Requested-With header"};
  if (!auth::originAllowed(s.header("Origin").c_str(), s.header("Referer").c_str(),
                           WiFi.localIP().toString().c_str(), ctx_.hostname))
    return {false, 403, "cross-site request refused"};
  return {true, 200, ""};
}

Dashboard::Check Dashboard::verifyPassword(const String& user, const String& pass) {
  WebServer& s = *ctx_.server;
  const uint32_t client = static_cast<uint32_t>(s.client().remoteIP());
  if (!ctx_.logins->allowed(client))
    return {false, 429, "too many failed logins; try again later", ctx_.logins->retryAfterSeconds(client)};
  if (!ctx_.passwords->verify(user.c_str(), pass.c_str())) {
    ctx_.logins->onFailure(client);
    ctx_.log->log(LogLevel::kWarn, kTag, "failed login from %s", s.client().remoteIP().toString().c_str());
    // Global brute-force brake without a lockout anyone could trigger: the single
    // web task spends a fixed second per failure (on top of PBKDF2), capping
    // guesses at ~1/s in total however many addresses an attacker uses.
    delay(1000);
    return {false, 401, "wrong user name or password"};
  }
  ctx_.logins->onSuccess(client);
  return {true, 200, ""};
}

// Decided in auth::RandomKey::check(). Wrong keys have a lockout of their own, with the same limits: a
// program that goes on with an old key would otherwise lock out the owner at that computer. No delay as for
// a wrong password: 160 random bits can't be found by trying, and it would only hold up the web task. For
// the same reason the right key works during a lockout, so that a new one in Home Assistant needn't wait.
Dashboard::Check Dashboard::verifyKey(auth::RandomKey& key, const char* given, const char* name) {
  const IPAddress from = ctx_.server->client().remoteIP();
  uint32_t retryAfter = 0;
  switch (key.check(given, static_cast<uint32_t>(from), retryAfter)) {
    case auth::KeyCheck::kOpen: return {true, 200, ""};
    case auth::KeyCheck::kLocked: return {false, 429, "too many wrong keys; try again later", retryAfter};
    case auth::KeyCheck::kWrong: break;
  }
  ctx_.log->log(LogLevel::kWarn, kTag, "wrong %s key from %s", name, from.toString().c_str());
  return {false, 401, "wrong key"};
}

bool Dashboard::hasSession() {
  char token[auth::SessionStore::kTokenLength + 1];
  return auth::cookieValue(ctx_.server->header("Cookie").c_str(), kSessionCookie, token, sizeof(token)) &&
         ctx_.sessions->valid(token);
}

Dashboard::Check Dashboard::check(Access access) {
  WebServer& s = *ctx_.server;
  const bool help = access == Access::kHelp || access == Access::kHelpPost;
  if (help) {  // before any answer: another site must not see whether the page is on
    s.sendHeader("Cache-Control", "no-store");
    s.sendHeader("Cross-Origin-Resource-Policy", "same-origin");
    s.sendHeader("X-Content-Type-Options", "nosniff");
    s.sendHeader("X-Frame-Options", "DENY");
  }
  if (!auth::hostAllowed(s.header("Host").c_str(), WiFi.localIP().toString().c_str(), ctx_.hostname))
    return {false, 403, "unknown Host header (use the device IP or its .local name)"};
  if (access == Access::kPublic) return {true, 200, ""};
  if (help) {
    if (!helpOn()) return {false, 403, help::kOffText};
    if (!util::isPrivateIpv4(ntohl(static_cast<uint32_t>(s.client().remoteIP()))))
      return {false, 403, "only for devices in this network"};
    return access == Access::kHelpPost ? postChecks() : Check{true, 200, ""};
  }
  // The same for the pause key. Nothing else opens its routes: no cookie and no password, which a browser
  // adds to requests of other sites by itself. So they need no X-Requested-With, only a last look at Origin.
  if (access == Access::kPauseKey) {
    if (!auth::originAllowed(s.header("Origin").c_str(), s.header("Referer").c_str(),
                             WiFi.localIP().toString().c_str(), ctx_.hostname))
      return {false, 403, "cross-site request refused"};
    const String header = s.header("Authorization");  // a copy: the key below points into it
    const char* key = auth::bearerKey(header.c_str());
    return key ? verifyKey(*ctx_.pauseKey, key, "pause") : Check{false, 401, "pause key required"};
  }
  // The key never gets past this line: what it opens is decided by the route alone, and it doesn't count
  // as a login of the owner (owner_).
  if (access == Access::kReadKey) {
    const String header = s.header("Authorization");  // a copy: the key below points into it
    const char* key = auth::bearerKey(header.c_str());
    if (key) return verifyKey(*ctx_.readKey, key, "read-only");
  } else if (access != Access::kRead) {
    const Check c = postChecks();
    if (!c.ok) return c;
  }
  if (!hasSession()) {
    // Scripts may still send Basic Auth; browsers get a plain 401 and the page's own
    // login form (no WWW-Authenticate, so no browser pop-up).
    String user, pass;
    if (!parseBasicAuth(s.header("Authorization"), user, pass)) return {false, 401, "login required"};
    const Check c = verifyPassword(user, pass);
    if (!c.ok) return c;
  }
  if (ctx_.passwords->mustChange() && access == Access::kAuth)
    return {false, 403, "set a dashboard password first"};
  // Something that a follower gets may change now. Here, so that no route can be forgotten.
  if (access != Access::kRead && access != Access::kReadKey && ctx_.follow) ctx_.follow->changed();
  owner_.loggedIn();  // counts once the request is over (requestEnded())
  return {true, 200, ""};
}

bool Dashboard::guard(Access access) {
  return reply(check(access));
}

bool Dashboard::reply(const Check& c) {
  if (c.ok) return true;
  if (c.retryAfter) ctx_.server->sendHeader("Retry-After", String(c.retryAfter));
  sendText(c.code, c.message);
  return false;
}

void Dashboard::route(const char* uri, HTTPMethod method, std::function<void()> fn,
                      std::function<void()> upload, int maxBody) {
  ctx_.server->addHandler(new BoundedRoute(uri, method, std::move(fn), std::move(upload), maxBody));
}

void Dashboard::begin() {
  WebServer& s = *ctx_.server;
  const char* headers[] = {"Host", "Origin", "Referer", "Cookie", kCsrfHeader};
  s.collectHeaders(headers, sizeof(headers) / sizeof(headers[0]));  // Authorization is always kept

  route("/", HTTP_GET, [this]() {
    if (!guard(Access::kPublic)) return;
    static const String csp = pageCsp(ctx_.check ? ctx_.check->zone() : "");
    ctx_.server->sendHeader("Content-Security-Policy", csp);
    ctx_.server->sendHeader("X-Frame-Options", "DENY");
    // Always gzip, whatever Accept-Encoding says: every browser takes it, and the
    // plain page isn't in the firmware (curl needs --compressed).
    ctx_.server->sendHeader("Content-Encoding", "gzip");
    sendBody(reinterpret_cast<const char*>(kPageGz), sizeof(kPageGz), "text/html", true);
  });
  // These names change with the content: asked for once per browser, not with every page.
  route(kScriptPath, HTTP_GET, [this]() {
    if (!guard(Access::kPublic)) return;
    sendVersionedHeaders();
    ctx_.server->sendHeader("Content-Encoding", "gzip");
    sendBody(reinterpret_cast<const char*>(kScriptGz), sizeof(kScriptGz), "text/javascript", true);
  });
  route(kFontPath, HTTP_GET, [this]() {
    if (!guard(Access::kPublic)) return;
    sendVersionedHeaders();
    sendBody(reinterpret_cast<const char*>(kFont), sizeof(kFont), "font/woff2", true);
  });
  route("/api/stats", HTTP_GET, [this]() { handleStats(); });
  route("/api/stats/settings", HTTP_GET, [this]() { handleStatsSettings(); });
  route("/api/health", HTTP_ANY, [this]() { handleHealth(); });     // public, GET only
  route("/metrics", HTTP_GET, [this]() { handleMetrics(); });       // these two also with the
  route("/api/summary", HTTP_GET, [this]() { handleSummary(); });   // read-only key
  route("/api/pause", HTTP_GET, [this]() { handlePauseState(); });  // these two only with the
  route("/api/pause", HTTP_POST, [this]() { handlePauseSet(); });   // pause key
  route("/api/key/new", HTTP_POST, [this]() { handleKeyNew(false); });
  route("/api/key/remove", HTTP_POST, [this]() { handleKeyRemove(false); });
  route("/api/key/pause/new", HTTP_POST, [this]() { handleKeyNew(true); });
  route("/api/key/pause/remove", HTTP_POST, [this]() { handleKeyRemove(true); });
  route("/api/config", HTTP_GET, [this]() { handleGetConfig(); });
  route("/api/config", HTTP_POST, [this]() { handleSetConfig(); });
  route("/api/login", HTTP_POST, [this]() { handleLogin(); });
  route("/api/logout", HTTP_POST, [this]() { handleLogout(); });
  route("/api/password", HTTP_POST, [this]() { handlePassword(); });
  route("/api/rules/add", HTTP_POST, [this]() { handleRule(true); });
  route("/api/rules/remove", HTTP_POST, [this]() { handleRule(false); });
  route("/api/why", HTTP_GET, [this]() { handleWhy(); });
  route("/api/check/start", HTTP_POST, [this]() { handleCheckStart(); });
  route("/api/check", HTTP_GET, [this]() { handleCheck(); });
  route("/api/rules/load", HTTP_POST, [this]() { handleRulesLoad(); });
  route("/api/rewrites/add", HTTP_POST, [this]() { handleRewrite(true); });
  route("/api/rewrites/remove", HTTP_POST, [this]() { handleRewrite(false); });
  route("/api/rewrites/reset", HTTP_POST, [this]() { handleRewritesReset(); });
  route("/help", HTTP_GET, [this]() { handleHelp(); });  // these four without a login
  route("/help/state", HTTP_GET, [this]() { handleHelpState(); });
  route("/help/pause", HTTP_POST, [this]() { handleHelpPause(); }, nullptr, help::kMaxBody);
  route("/help/ask", HTTP_POST, [this]() { handleHelpAsk(); }, nullptr, help::kMaxBody);
  route("/api/help", HTTP_GET, [this]() { handleHelpRequests(); });
  route("/api/help/answer", HTTP_POST, [this]() { handleHelpAnswer(); });
  route("/api/help/clear", HTTP_POST, [this]() { handleHelpClear(); });
  route("/api/log", HTTP_GET, [this]() { handleLog(); });
  route("/api/log/clear", HTTP_POST, [this]() { handleLogClear(); });
  route("/api/history", HTTP_GET, [this]() { handleHistory(); });
  route("/api/clients/ban", HTTP_POST, [this]() { handleBan(); });
  route("/api/devices/set", HTTP_POST, [this]() { handleDevice(); });
  route("/api/devices/reset", HTTP_POST, [this]() { handleDevicesReset(false); });
  route("/api/bans/reset", HTTP_POST, [this]() { handleDevicesReset(true); });
  route("/api/profiles", HTTP_GET, [this]() { handleProfiles(); });
  route("/api/profiles", HTTP_POST, [this]() { handleProfileSet(); });
  route("/api/profiles/remove", HTTP_POST, [this]() { handleProfileRemove(); });
  route("/api/profiles/pause", HTTP_POST, [this]() { handleProfilePause(); });
  route("/api/profiles/device", HTTP_POST, [this]() { handleProfileDevice(); });
  route("/api/profiles/reset", HTTP_POST, [this]() { handleProfilesReset(); });
  route("/api/blocking/pause", HTTP_POST, [this]() { handlePause(); });
  route("/api/blocking/resume", HTTP_POST, [this]() {
    if (!guard(Access::kAuth)) return;
    ctx_.clients->resume();
    sendText(200, "blocking resumed");
  });
  route("/api/blocklist/settings", HTTP_POST, [this]() { handleBlocklistSettings(); });
  route("/api/blocklist/update", HTTP_POST, [this]() {
    if (!guard(Access::kAuth)) return;
    if (!storageOk()) {
      sendText(507, kNoStorage);
      return;
    }
    ctx_.blocklist->requestUpdate();
    sendText(200, "update queued; the result appears on the Blocking page");
  });
  route("/api/cache/flush", HTTP_POST, [this]() {
    if (!guard(Access::kAuth)) return;
    ctx_.dns->flushCache();
    sendText(200, "cache flushed");
  });
  route("/api/upstreams/test", HTTP_POST, [this]() {
    if (!guard(Access::kAuth)) return;
    if (ctx_.dns->startUpstreamTest())
      sendText(200, "testing every upstream; the results appear in Settings, under DNS provider");
    else
      sendText(409, "an upstream test is already running");
  });
  route("/api/wifi/forget", HTTP_POST, [this]() {
    if (!guard(Access::kAuth)) return;
    if (!mayRestart()) return;
    sendText(200, "Wi-Fi forgotten; rebooting into the setup portal");
    resetNetwork(*ctx_.kv);
    saveAndRestart("Wi-Fi forgotten (dashboard)");
  });
#ifdef ADBLOCK_SELFTEST
  route("/api/selftest", HTTP_POST, [this]() {
    if (!guard(Access::kAuth)) return;
    const String what = ctx_.server->arg("hang");
    sendText(200, "self-test: hanging " + what);
    ctx_.server->client().stop();  // the answer must leave before a web-task hang
    if (ctx_.selftest) ctx_.selftest(what);
  });
#endif
  route("/api/reboot", HTTP_POST, [this]() {
    if (!guard(Access::kAuth)) return;
    if (!mayRestart()) return;
    sendText(200, "rebooting");
    saveAndRestart("Reboot button (dashboard)");
  });
  route("/api/follow", HTTP_GET, [this]() { handleFollow(); });
  route("/api/follow/key", HTTP_POST, [this]() { handleFollowKey(); });
  route("/api/follow/key/remove", HTTP_POST, [this]() { handleFollowKeyRemove(); });
  route("/api/follow/start", HTTP_POST, [this]() { handleFollowStart(); });
  route("/api/follow/stop", HTTP_POST, [this]() { handleFollowStop(); });
  route("/api/follow/now", HTTP_POST, [this]() { handleFollowNow(); });
  route(  // another blocker, without a login: only a sealed request gets an answer
      "/api/follow/pull", HTTP_POST, [this]() { handleFollowPull(); }, nullptr, 1024);
  route("/api/storage/reset", HTTP_POST, [this]() { handleStorageReset(); });
  route("/api/settings/export", HTTP_GET, [this]() { handleExport(); });
  route(
      "/api/settings/import", HTTP_POST, [this]() { handleImportDone(); },
      [this]() { handleImportUpload(); });
  route(
      "/api/blocklist/upload", HTTP_POST, [this]() { handleListUploadDone(); },
      [this]() { handleListUpload(); });
  route(
      "/api/firmware", HTTP_POST, [this]() { handleFirmwareUploadDone(); },
      [this]() { handleFirmwareUpload(); });
  route(nullptr, HTTP_ANY, [this]() {  // anything else, with the same body limit
    if (!guard(Access::kPublic)) return;
    // Like the files above: how a missing one fails would tell another site which version this is.
    ctx_.server->sendHeader("Cross-Origin-Resource-Policy", "same-origin");
    sendText(404, "not found");
  });
}

void Dashboard::handleStats() {
  if (!guard(Access::kRead)) return;
  // Keep the original response for scripts and older dashboards. The dashboard
  // requests a smaller view between full settings refreshes.
  const bool live = ctx_.server->arg("view") == "live";
  const uint32_t up = static_cast<uint32_t>(ctx_.clock->monotonicMs() / 1000);
  char uptime[24];
  snprintf(uptime, sizeof(uptime), "%lud %luh %lum", static_cast<unsigned long>(up / 86400),
           static_cast<unsigned long>((up % 86400) / 3600), static_cast<unsigned long>((up % 3600) / 60));
  const app::BlocklistStatus bl = ctx_.blocklist->status(!live);
  const app::DnsStats d = ctx_.dns->stats();
  const cache::CacheStats cs = ctx_.dns->cacheStats();
  const app::UpstreamSnapshot us = ctx_.dns->upstreams();

  String body;
  util::CompactJson<String> j(body, 4096);
  j << "{\"version\":" << q(ctx_.version) << ",\"hostname\":" << q(ctx_.hostname);
  if (!live) j << ",\"updateUrl\":" << q(UPDATE_BASE_URL);
  j << ",\"signedUpdates\":" << b(platform::signingKeys().any());
  wifi_ap_record_t ap = {};
  const bool joined = esp_wifi_sta_get_ap_info(&ap) == ESP_OK;
  char bssid[clients::kMacText] = "";
  if (joined) clients::formatMac(ap.bssid, bssid);
  j << ",\"ip\":" << q(WiFi.localIP().toString()) << ",\"rssi\":" << (joined ? ap.rssi : 0)
    << ",\"wifi\":{\"bssid\":\"" << bssid << "\",\"channel\":" << (joined ? ap.primary : 0)
    << ",\"weak\":" << b(ctx_.health && ctx_.health->wifiWeak.load()) << "}";
  j << ",\"uptime\":" << q(uptime) << ",\"uptimeSec\":" << up << ",\"heap\":" << ESP.getFreeHeap()
    << ",\"heapMin\":" << ESP.getMinFreeHeap() << ",\"heapBlock\":" << ESP.getMaxAllocHeap()
    << ",\"psram\":" << ESP.getFreePsram() << ",\"temp\":" << static_cast<double>(temperatureRead())
    << ",\"cpuMhz\":" << getCpuFrequencyMhz();
  j << ",\"setupRequired\":" << b(ctx_.passwords->mustChange());
  if (!live) writeRestart(j, ctx_.restart);
  j << ",\"timeSynced\":" << b(bl.timeSynced) << ",\"now\":" << q(formatTime(time(nullptr)));
  {
    const sched::RebootPlan& rp = ctx_.config->reboot;
    util::CivilTime next;
    char when[20] = "";
    if (ctx_.nextReboot && ctx_.nextReboot(next))
      snprintf(when, sizeof(when), "%04d-%02d-%02d %02d:%02d", next.year, next.month, next.day, next.hour,
               next.minute);
    j << ",\"reboot\":{\"mode\":" << q(sched::rebootModeName(rp.mode)) << ",\"next\":" << q(when)
      << ",\"nextDay\":" << (when[0] ? util::weekday(next) : -1) << "}";
  }
  j << ",\"blocking\":" << b(ctx_.clients->blockingOn())
    << ",\"resumeIn\":" << ctx_.clients->resumeInSeconds();
  j << ",\"dns\":{\"queries\":" << d.queries << ",\"tcp\":" << d.tcpQueries << ",\"blocked\":" << d.blocked
    << ",\"local\":" << d.local << ",\"cacheHits\":" << d.cacheHits << ",\"stale\":" << d.stale
    << ",\"forwarded\":" << d.forwarded << ",\"servfail\":" << d.servfail << ",\"rewritten\":" << d.rewritten
    << ",\"disguised\":" << d.disguised << ",\"rebind\":" << d.rebind << ",\"sendFailed\":" << d.sendFailed
    << ",\"cacheEntries\":" << cs.entries << "}";
  j << ",\"plainFallback\":" << b(us.plainFallback) << ",\"oldAnswers\":" << b(ctx_.config->serveStale)
    << ",\"upstreamTest\":" << b(us.testing) << ",\"upstreams\":[";
  for (size_t i = 0; i < us.count; i++) {
    const upstream::UpstreamStatus& u = us.status[i];
    if (i) j << ",";
    j << "{\"name\":" << q(u.name) << ",\"encrypted\":" << b(u.authenticated)
      << ",\"state\":" << q(upstream::healthStateName(u.state)) << ",\"retryDue\":" << b(u.retryDue)
      << ",\"ok\":" << u.stats.ok << ",\"failed\":" << u.stats.failed
      << ",\"latencyMs\":" << u.stats.lastLatencyMs;
    if (u.probe.result != upstream::ProbeResult::kNone) {
      j << ",\"test\":{\"result\":" << q(upstream::probeResultName(u.probe.result))
        << ",\"ms\":" << u.probe.latencyMs << ",\"rcode\":" << u.probe.rcode
        << ",\"tlsError\":" << u.probe.tlsError << "}";
    }
    j << "}";
  }
  j << "],\"blocklist\":{\"entries\":" << bl.entries << ",\"inMemory\":" << b(bl.inMemory)
    << ",\"built\":" << q(formatTime(bl.buildTime)) << ",\"lastAttempt\":" << q(formatTime(bl.lastAttempt))
    << ",\"lastOk\":" << b(bl.lastOk) << ",\"lastResult\":" << q(bl.lastResult)
    << ",\"source\":" << q(update::listSourceName(bl.source)) << ",\"downloading\":" << b(bl.downloading)
    << ",\"from\":" << q(bl.from);
  if (!live) {
    j << ",";
    writeBlocklistSettings(j, bl);
  }
  j << "}";
  writeRulesState(j, ctx_.blocklist->ruleProblems());
  if (ctx_.health) j << ",\"storage\":" << q(diag::storageStateName(ctx_.health->storage));
  j << ",\"dnsRunning\":" << b(ctx_.dns->running());
  j << ",\"rewrites\":{\"max\":" << (rules::RewriteTable::kMax) << ",\"items\":[";
  if (ctx_.rewrites) {
    const auto rw = ctx_.rewrites->list();
    for (size_t i = 0; i < rw.size(); i++) {
      const rules::RewriteView& r = rw[i];
      const char* kind = r.kind == rules::TargetKind::kIpv4   ? "ipv4"
                         : r.kind == rules::TargetKind::kIpv6 ? "ipv6"
                                                              : "alias";
      j << (i ? "," : "") << "{\"d\":" << q(r.domain) << ",\"t\":" << q(r.target) << ",\"k\":\"" << kind
        << "\",\"s\":" << r.secondsLeft << ",\"wait\":" << b(r.pending) << "}";
    }
  }
  j << "],\"incomplete\":" << b(ctx_.rewrites && ctx_.rewrites->incomplete()) << "},\"clients\":[";
  size_t cursor = 0;
  clients::DeviceView dev;
  for (bool first = true; ctx_.clients->devices().next(cursor, dev); first = false) {
    char ip[clients::kIpText] = "", mac[clients::kMacText];
    if (dev.key.ip) clients::formatIp(dev.key.ip, ip);
    clients::formatMac(dev.key.mac, mac);  // zeros: not known
    j << (first ? "" : ",") << "{\"ip\":\"" << ip << "\",\"mac\":\"" << mac
      << "\",\"blocked\":" << dev.blocked << ",\"allowed\":" << dev.allowed << ",\"banned\":" << b(dev.banned)
      << ",\"name\":" << q(dev.name) << ",\"type\":\"" << clients::deviceTypeName(dev.type) << "\",\"key\":\""
      << (dev.key.hasMac && !dev.key.shared ? "mac" : "ip") << "\",\"seen\":" << b(dev.seen);
    if (dev.profile) j << ",\"profile\":" << dev.profile;
    clients::FoundView found;  // only a claim of the device: the page says so
    if (ctx_.finder && ctx_.finder->find(dev.key, found)) {
      if (*found.name) j << ",\"found\":" << q(found.name);
      if (found.type != clients::DeviceType::kNone)
        j << ",\"foundType\":\"" << clients::deviceTypeName(found.type) << "\"";
    }
    j << "}";
  }
  const family::ProfileStore& profiles = ctx_.profiles->store();
  j << "],\"devicesIncomplete\":" << b(ctx_.clients->devices().namesIncomplete())
    << ",\"bansIncomplete\":" << b(ctx_.clients->devices().bansIncomplete())
    << ",\"family\":{\"profiles\":" << profiles.size() << ",\"incomplete\":" << b(profiles.incomplete())
    << "},\"help\":{\"on\":" << b(helpOn()) << ",\"waiting\":" << helpWaiting() << "},\"follow\":\""
    << (ctx_.follow ? ctx_.follow->role() : "none") << "\"";
  if (live) j << "}";
  if (!j.ok()) {
    sendText(503, "not enough memory for dashboard JSON");
    return;
  }
  if (live)
    ctx_.server->send(200, "application/json", body);
  else
    sendWithRules(body);
}

// Independent settings view for clients that already have current live stats.
// The built-in dashboard still uses the combined response when both are due, so
// opening a tab or refreshing settings does not require an extra HTTP request.
void Dashboard::handleStatsSettings() {
  if (!guard(Access::kRead)) return;
  const app::BlocklistStatus bl = ctx_.blocklist->status();
  String body;
  DashboardJson j(body, 1024);
  j << "{\"updateUrl\":" << q(UPDATE_BASE_URL);
  writeRestart(j, ctx_.restart);
  j << ",\"blocklist\":{\"source\":" << q(update::listSourceName(bl.source)) << ",";
  writeBlocklistSettings(j, bl);
  j << "}";
  writeRulesState(j, ctx_.blocklist->ruleProblems());
  if (!j.ok()) {
    sendText(503, "not enough memory for dashboard JSON");
    return;
  }
  sendWithRules(body);
}

// Password-free status for uptime monitors (ARCHITECTURE.md §9): only the fixed,
// harmless fields of diag::writeHealthJson(), never anything about clients, names or
// settings. Built in a stack buffer (no String) so a host polling it can't fragment
// the heap; answers during first-boot setup too.
void Dashboard::handleHealth() {
  WebServer& s = *ctx_.server;
  if (!guard(Access::kPublic)) return;  // Host check (DNS rebinding)
  if (s.method() != HTTP_GET) {
    s.sendHeader("Allow", "GET");
    sendText(405, "use GET");
    return;
  }
  const diag::HealthInput in = healthInput();
  // Static, not on the 10 KB web-task stack (only the web task runs route handlers).
  static char body[diag::kHealthJsonCap];
  const size_t len = diag::writeHealthJson(in, diag::evaluateHealth(in), ctx_.version,
                                           ctx_.health ? ctx_.health->build : "", body, sizeof(body));
  if (len == 0) {
    sendText(500, "health report too long");
    return;
  }
  s.sendHeader("Cache-Control", "no-store");
  s.send_P(200, "application/json", body, len);
}

// For /api/health, /api/summary and /metrics. Copies of counters and atomics, nothing is allocated.
diag::HealthInput Dashboard::healthInput() {
  const app::BlocklistHealth bl = ctx_.blocklist->health();
  const app::UpstreamSnapshot us = ctx_.dns->upstreams();
  const hal::IClock& clock = *ctx_.clock;
  const int64_t now = clock.unixTime();
  const int32_t utcOffset = static_cast<int32_t>(util::unixFromCivil(clock.localTime(), 0) - now);

  diag::HealthInput in;
  in.uptimeS = static_cast<uint32_t>(clock.monotonicMs() / 1000);
  in.blockingOn = ctx_.clients->blockingOn();
  in.entries = bl.entries;
  in.inMemory = bl.inMemory;
  in.listLoading = bl.loading;
  in.updateAttempted = bl.lastAttempt > 0;
  in.lastUpdateOk = bl.lastOk;
  in.listUploaded = bl.uploaded;
  in.leftUploadUnix = bl.leftUploadAt;
  in.lastSuccessUnix =
      diag::blocklistSuccessUnix(bl.lastOk, bl.lastAttempt, bl.lastSuccessDate, bl.buildTime, utcOffset);
  in.timeSynced = bl.timeSynced;
  in.nowUnix = now;
  in.plainFallback = us.plainFallback;
  in.encryptedHealthy = diag::anyEncryptedHealthy(us.status, us.count);
  in.heapBlock = ESP.getMaxAllocHeap();
  in.heapMin = ESP.getMinFreeHeap();
  in.rssi = WiFi.RSSI();
  in.resetCause = ctx_.restart ? ctx_.restart->cause : diag::ResetCause::kUnknown;

  const app::DnsStats d = ctx_.dns->stats();
  in.queries = d.queries;
  in.blocked = d.blocked;
  in.forwarded = d.forwarded;
  in.cached = d.cacheHits;
  in.servfail = d.servfail;
  in.udpDropped = d.dropped;
  in.rateLimited = d.rateLimited;
  const app::DnsLatency lat = ctx_.dns->latency();
  in.answerMsAvg = lat.answer.avgMs;
  in.answerSamples = lat.answer.samples;
  in.upstreamMsAvg = lat.upstream.avgMs;
  in.upstreamSamples = lat.upstream.samples;
  in.cacheEntries = ctx_.dns->cacheStats().entries;
  in.dnsRunning = ctx_.dns->running();
  in.heapFree = ESP.getFreeHeap();
  in.psramFree = ESP.getFreePsram();
  in.socketsUsed =
      diag::countOpenSockets(LWIP_SOCKET_OFFSET, [](int fd) { return lwip_fcntl(fd, F_GETFL, 0) >= 0; });
  const float temp = temperatureRead();
  in.tempKnown = !isnan(temp);
  in.tempC = in.tempKnown ? temp : 0;
  in.nextUpdateInMin = bl.nextRunInMin;
  in.lastResult = bl.lastResult;
  const rules::RuleProblems rp = ctx_.blocklist->ruleProblems();
  in.rulesSkipped = rp.skipped;
  in.rulesIncomplete = rp.blockIncomplete || rp.allowIncomplete || rp.timedIncomplete;
  in.profilesIncomplete = ctx_.profiles->store().incomplete();
  in.bansIncomplete = ctx_.clients->devices().bansIncomplete();
  in.rewritesIncomplete = ctx_.rewrites && ctx_.rewrites->incomplete();
  in.followStale = ctx_.follow && ctx_.follow->stale();
  if (const HealthSources* h = ctx_.health) {
    in.fsKnown = h->fsKnown.load();
    in.fsUsedPct = h->fsUsedPct.load();
    in.fsFreeBytes = h->fsFreeBytes.load();
    in.droppedRise = h->droppedRise.load();
    in.wifiReconnects = h->wifiReconnects.load();
    in.wifiWeak = h->wifiWeak.load();
    in.bootCount = h->bootCount;
    in.crashCount = h->crashCount;
    in.otaRolledBack = h->otaRolledBack;
    in.storageOk = h->storage == diag::StorageState::kOk;
    in.otaPending = h->otaPending.load();
    in.livenessOk = !h->liveness || h->liveness->stuckNow() == nullptr;
  }
  return in;
}

void Dashboard::handleGetConfig() {
  if (!guard(Access::kRead)) return;
  const config::AppConfig& c = *ctx_.config;
  String body;
  util::CompactJson<String> j(body, 512);
  j << "{\"up_pri\":" << q(config::providerName(c.primary))
    << ",\"up_sec\":" << q(config::providerName(c.secondary));
  j << ",\"up_doh\":" << b(c.dohFallback) << ",\"up_plain\":" << b(c.plainFallback)
    << ",\"stale\":" << b(c.serveStale);
  j << ",\"up_cip\":" << q(c.customIp) << ",\"up_cip2\":" << q(c.customIp2)
    << ",\"up_cname\":" << q(c.customName) << ",\"up_cdoh\":" << b(c.customDoh);
  j << ",\"pad\":" << b(c.padding) << ",\"ad\":" << b(c.passAd) << ",\"blk_ttl\":" << c.blockedTtl;
  j << ",\"ff_canary\":" << b(c.firefoxCanary) << ",\"icloud\":" << b(c.icloudRelay)
    << ",\"priv_rev\":" << b(c.privateReverse) << ",\"cname\":" << b(c.checks.cname)
    << ",\"rebind\":" << b(c.checks.rebind) << ",\"find_names\":" << b(c.findNames);
  char rbTime[8];
  snprintf(rbTime, sizeof(rbTime), "%02u:%02u", c.reboot.hour % 24u, c.reboot.minute % 60u);
  j << ",\"hostname\":" << q(c.hostname);
  // On DHCP the form shows the current lease: switching to static keeps that address.
  const bool fixed = c.ip.enabled;
  j << ",\"ip_mode\":" << q(fixed ? "static" : "dhcp")
    << ",\"ip_addr\":" << q(fixed ? String(c.ip.address) : WiFi.localIP().toString())
    << ",\"ip_mask\":" << q(fixed ? String(c.ip.mask) : WiFi.subnetMask().toString())
    << ",\"ip_gw\":" << q(fixed ? String(c.ip.gateway) : WiFi.gatewayIP().toString());
  j << ",\"tz\":" << q(c.timezone) << ",\"log\":" << c.logLevel << ",\"cpu_mhz\":" << c.cpuMhz;
  j << ",\"rb_mode\":" << q(sched::rebootModeName(c.reboot.mode)) << ",\"rb_day\":" << c.reboot.weekday
    << ",\"help\":" << b(c.helpPage) << ",\"btn_pause\":" << b(c.buttonPause)
    << ",\"led\":" << q(diag::lightModeName(c.light)) << ",\"led_pin\":" << c.lightPin
    << ",\"rb_time\":" << q(rbTime) << ",\"qlog\":" << q(diag::queryLogLevelName(c.queryLog));
  // The keys for programs: whether there is one, and how many seconds ago it was used (-1: not since the
  // start).
  j << ",\"key\":" << b(ctx_.readKey->exists()) << ",\"key_used\":" << ctx_.readKey->usedSecondsAgo();
  j << ",\"pause_key\":" << b(ctx_.pauseKey->exists())
    << ",\"pause_key_used\":" << ctx_.pauseKey->usedSecondsAgo() << "}";
  if (!j.ok()) {
    sendText(503, "not enough memory for dashboard JSON");
    return;
  }
  ctx_.server->send(200, "application/json", body);
}

void Dashboard::handleSetConfig() {
  if (!guard(Access::kAuth)) return;
  WebServer& s = *ctx_.server;
  config::AppConfig next = *ctx_.config;
  for (int i = 0; i < s.args(); i++) {
    const String k = s.argName(i);
    if (k == "plain") continue;  // WebServer exposes the raw body under "plain"
    const config::SetResult r = config::setField(next, k.c_str(), s.arg(i).c_str());
    if (r != config::SetResult::kOk) {
      sendText(400, config::fieldError(k.c_str()));
      return;
    }
  }
  const char* why = nullptr;
  if (!config::validate(next, &why)) {
    sendText(400, why);
    return;
  }
  if (!follow::sameCopied(*ctx_.config, next) && !mayEdit()) return;
  const bool restart = config::requiresRestart(*ctx_.config, next);
  if (restart && !mayRestart()) return;
  const bool newIp = !config::sameAddressing(ctx_.config->ip, next.ip);
  const bool tryIp = newIp && next.ip.enabled;
  if (tryIp) {
    IPAddress addr, gateway;
    addr.fromString(next.ip.address);
    gateway.fromString(next.ip.gateway);
    if (addr != WiFi.localIP() && platform::addressAnswers(static_cast<uint32_t>(addr))) {
      sendText(409, String("static IP: another device uses ") + next.ip.address +
                        " (or did in the last 5 minutes)");
      return;
    }
    // Logging in from the LAN works without a gateway, so the trial can't catch a wrong
    // one. Only checkable from inside its subnet.
    const uint32_t mask = static_cast<uint32_t>(WiFi.subnetMask());
    const bool sameSubnet =
        ((static_cast<uint32_t>(gateway) ^ static_cast<uint32_t>(WiFi.localIP())) & mask) == 0;
    if (gateway != WiFi.gatewayIP() && sameSubnet &&
        !platform::addressAnswers(static_cast<uint32_t>(gateway))) {
      sendText(400, String("static IP: no router answers at ") + next.ip.gateway);
      return;
    }
  }
  if ((tryIp && !ctx_.ipTrial->prepare(next.ip)) || !config::save(*ctx_.kv, next)) {
    sendText(500, "not all settings could be saved");
    return;
  }
  const bool renamed = strcmp(ctx_.config->hostname, next.hostname) != 0;
  const bool cpuChanged = ctx_.config->cpuMhz != next.cpuMhz;
  *ctx_.config = next;
  if (ctx_.applyLive) ctx_.applyLive(next);  // also before a restart: a stricter qlog erases now
  ctx_.log->log(LogLevel::kInfo, kTag, "settings saved%s", restart ? "; restarting" : "");
  if (restart) {
    if (tryIp)
      sendText(200, String("saved; restarting. Log in at http://") + next.ip.address +
                        " within 10 minutes to keep this address");
    else if (newIp)
      sendText(200, String("saved; restarting with DHCP. Open http://") + next.hostname + ".local");
    else if (renamed)
      sendText(200, String("saved; restarting. Open http://") + next.hostname + ".local or the device IP");
    else if (cpuChanged)
      sendText(200, "saved; restarting to apply CPU speed");
    else
      sendText(200, "saved; restarting to apply DNS settings");
    saveAndRestart(newIp        ? "IP address changed (dashboard)"
                   : renamed    ? "hostname changed (dashboard)"
                   : cpuChanged ? "CPU speed changed (dashboard)"
                                : "DNS settings changed");
  }
  sendText(200, "saved");
}

void Dashboard::handleLogin() {
  Check c = check(Access::kPublic);
  if (c.ok) c = postChecks();
  if (c.ok) c = verifyPassword(ctx_.server->arg("user"), ctx_.server->arg("pass"));
  if (!reply(c)) return;
  if (ctx_.ipTrial->active()) {  // this login proves the new address works
    const bool kept = ctx_.ipTrial->keep();
    ctx_.log->log(kept ? LogLevel::kInfo : LogLevel::kError, kTag,
                  kept ? "static IP confirmed" : "static IP not saved (NVS); log in again to retry");
  }
  char token[auth::SessionStore::kTokenLength + 1];
  ctx_.sessions->create(token);
  // No Max-Age: a browser-session cookie; the board ends it after 30 min idle or 24 h.
  ctx_.server->sendHeader("Set-Cookie",
                          String(kSessionCookie) + "=" + token + "; Path=/; HttpOnly; SameSite=Strict");
  ctx_.server->sendHeader("Cache-Control", "no-store");
  sendText(200, ctx_.passwords->mustChange() ? "setup" : "ok");
}

void Dashboard::handleLogout() {
  Check c = check(Access::kPublic);
  if (c.ok) c = postChecks();
  if (!c.ok) {
    sendText(c.code, c.message);
    return;
  }
  char token[auth::SessionStore::kTokenLength + 1];
  if (auth::cookieValue(ctx_.server->header("Cookie").c_str(), kSessionCookie, token, sizeof(token)))
    ctx_.sessions->revoke(token);
  ctx_.server->sendHeader("Set-Cookie",
                          String(kSessionCookie) + "=; Path=/; Max-Age=0; HttpOnly; SameSite=Strict");
  sendText(200, "logged out");
}

void Dashboard::handlePassword() {
  if (!guard(Access::kAuthDuringSetup)) return;
  // The current password (or the setup code) goes through the same lockout and delay
  // as a login: a stolen session cookie must not allow unlimited guesses.
  const Check cur = verifyPassword(ctx_.passwords->user(), ctx_.server->arg("current"));
  if (!cur.ok) {
    // 400, not 401: the page treats any 401 as "session ended" and logs out.
    if (cur.code == 401)
      sendText(400, "current password is wrong");
    else
      reply(cur);  // 429 + Retry-After while locked out
    return;
  }
  const char* why = nullptr;
  if (!ctx_.passwords->change(ctx_.server->arg("current").c_str(), ctx_.server->arg("next").c_str(), &why)) {
    sendText(400, why ? why : "rejected");
    return;
  }
  ctx_.log->log(LogLevel::kInfo, kTag, "dashboard password changed");
  ctx_.sessions->revokeAll();  // every browser, this one included, logs in again
  ctx_.server->sendHeader("Set-Cookie",
                          String(kSessionCookie) + "=; Path=/; Max-Age=0; HttpOnly; SameSite=Strict");
  sendText(200, "password changed; log in with the new one");
}

void Dashboard::handleRule(bool add) {
  if (!guard(Access::kAuth)) return;
  WebServer& s = *ctx_.server;
  const bool allow = s.arg("list") == "allow";
  const String d = s.arg("d");
  const bool timed = add && s.hasArg("s");  // for a while: seconds
  uint32_t seconds = 0, client = 0;
  if (timed && !allow) {
    sendText(400, "only allow rules can have a duration");
    return;
  }
  if (timed && !rules::parseAllowSeconds(s.arg("s").c_str(), s.arg("s").length(), seconds)) {
    sendText(400, "duration must be 60 to 86400 seconds (24 h)");
    return;
  }
  if (add && s.hasArg("client") &&
      !diag::whyClient(s.arg("client").c_str(), s.arg("client").length(), client)) {
    sendText(400, "client must be an IPv4 address of your network");
    return;
  }
  if (!timed && (add || !allow || ctx_.blocklist->lastingRule(true, d)) && !mayEdit()) return;
  String msg;
  int code;
  if (add && allow)
    code = addAllowRule(d, seconds, client, msg);
  else
    code = ruleAnswer(add ? ctx_.blocklist->addRule(allow, d) : ctx_.blocklist->removeRule(allow, d), false,
                      add, msg);
  sendText(code, msg);
}

int Dashboard::addAllowRule(const String& domain, uint32_t seconds, uint32_t client, String& msg) {
  if (!seconds && ctx_.follow && ctx_.follow->locked()) {  // the help page's answers come here too
    msg = follow::kLocked;
    return 409;
  }
  bool thisRunOnly = false;
  const rules::RuleProblems before = ctx_.blocklist->ruleProblems();
  const rules::RuleStatus st = seconds ? ctx_.blocklist->addTimedAllow(domain, seconds, thisRunOnly)
                                       : ctx_.blocklist->addRule(true, domain);
  const int code = ruleAnswer(st, seconds != 0, true, msg);
  if (code != 200) return code;
  const String now = allowedText(domain, client);
  if (now.length()) msg = now;
  if (thisRunOnly) msg += "; the clock isn't set yet, so a restart ends it";
  char over[rules::kMaxRuleDomain + 80];
  rules::warnGoesOver(before, ctx_.blocklist->ruleProblems(), *ctx_.blocklist->rules(false), domain.c_str(),
                      over, sizeof(over));
  if (over[0]) msg += String("; ") + over;
  return code;
}

int Dashboard::ruleAnswer(rules::RuleStatus st, bool timed, bool add, String& msg) const {
  switch (st) {
    case rules::RuleStatus::kOk: msg = "ok"; return 200;
    case rules::RuleStatus::kInvalidDomain: msg = "invalid domain"; return 400;
    case rules::RuleStatus::kNotFound: msg = "not found"; return 400;
    case rules::RuleStatus::kListFull:
      msg = "list full (" + String(timed ? rules::TimedAllowTable::kMax : app::BlocklistManager::kMaxRules) +
            " rules): remove one first";
      return 409;
    case rules::RuleStatus::kPatternsFull:
      msg = "pattern list full (" + String(rules::kMaxPatterns) + "): remove one first";
      return 409;
    case rules::RuleStatus::kNotSaved: msg = kNotSaved; return 507;
    case rules::RuleStatus::kNotLoaded: msg = storageOk() ? kNotLoaded : kNoStorage; return 507;
    case rules::RuleStatus::kTimedNotLoaded:
      msg = !storageOk() ? kNoStorage : add ? kTimedNotAdded : kTimedNotRemoved;
      return 507;
    case rules::RuleStatus::kNoMemory: break;
  }
  msg = "not saved: not enough free memory";
  return 507;
}

// After a start without the custom rules, or one that could not read a list to its end.
// timed=1, sent by the card that warns about it: timed rules that still can't be read go.
void Dashboard::handleRulesLoad() {
  if (!guard(Access::kAuth)) return;
  if (!storageOk()) {
    sendText(507, kNoStorage);
    return;
  }
  bool gaveUp;
  const rules::RuleStatus st = ctx_.blocklist->reloadRules(ctx_.server->arg("timed") == "1", gaveUp);
  String msg = st == rules::RuleStatus::kOk         ? "custom rules loaded"
               : st == rules::RuleStatus::kNoMemory ? "not loaded: not enough free memory"
               : st == rules::RuleStatus::kNotSaved
                   ? "the timed allow rules can't be read, and their file can't be replaced: storage is "
                     "full or failing"
               : st == rules::RuleStatus::kTimedNotLoaded
                   ? "the timed allow rules can't be read completely; what could be read applies"
                   : "a rule list on flash can't be read completely; what could be read applies";
  if (gaveUp) msg += "; timed allow rules that could not be read were removed";
  sendText(st == rules::RuleStatus::kOk ? 200 : 507, msg);
}

void Dashboard::handleRewrite(bool add) {
  if (!guard(Access::kAuth)) return;
  if (!ctx_.rewrites) {
    sendText(503, "rewrites unavailable");
    return;
  }
  WebServer& s = *ctx_.server;
  const String d = s.arg("d"), t = s.arg("t");
  if (d.length() > 300 || t.length() > 300) {
    sendText(400, "too long");
    return;
  }
  if (((add && s.arg("m") == "0") || ctx_.rewrites->permanentAt(d, t)) && !mayEdit()) return;
  rules::RewriteStatus st;
  bool writeFailed = false;
  if (add) {
    // Whole minutes, 1..1440, or 0 = for good. toInt() reads "15abc" as 15: insist on digits only.
    const String m = s.arg("m");
    bool digits = m.length() > 0 && m.length() <= 5;
    for (size_t i = 0; digits && i < m.length(); i++) digits = m[i] >= '0' && m[i] <= '9';
    st = digits ? ctx_.rewrites->add(d, t, static_cast<uint32_t>(m.toInt()), writeFailed)
                : rules::RewriteStatus::kBadDuration;
  } else {
    st = ctx_.rewrites->remove(d, t, writeFailed);
  }
  const int code = rules::rewriteOk(st)                                                         ? 200
                   : st == rules::RewriteStatus::kNotLoaded                                     ? 507
                   : st == rules::RewriteStatus::kNotFound                                      ? 404
                   : st == rules::RewriteStatus::kConflict || st == rules::RewriteStatus::kFull ? 409
                                                                                                : 400;
  String msg = rules::rewriteStatusMessage(st);
  if (st == rules::RewriteStatus::kNotLoaded && !storageOk()) msg = kNoStorage;
  // It works until a restart, and the device keeps trying to save it: not an error.
  if (writeFailed) msg += "; not saved yet: storage is full or failing (trying again every minute)";
  sendText(code, msg);
}

// The way out while the stored rewrites can't be read: edits are refused until then.
void Dashboard::handleRewritesReset() {
  if (!guard(Access::kAuth)) return;
  if (!mayEdit()) return;
  if (!ctx_.rewrites) {
    sendText(503, "rewrites unavailable");
    return;
  }
  if (!storageOk()) {
    sendText(507, kNoStorage);
    return;
  }
  using Result = rules::RewriteStore::StartAgain;
  Result result = Result::kNotNeeded;
  if (!startAgain([&]() { return (result = ctx_.rewrites->startAgain()) == Result::kDone; })) return;
  switch (result) {
    case Result::kNotNeeded: sendText(409, "not needed: the saved rewrites were read completely"); break;
    case Result::kReadable:
      sendText(200, "the saved rewrites could be read completely this time; none is lost");
      break;
    case Result::kDone: {
      const size_t n = ctx_.rewrites->list().size();
      sendText(200, (n ? "started again with the " + String(n) + " rewrite" + (n == 1 ? "" : "s") +
                             " that could be read; the rest is lost"
                       : String("started again without rewrites: none could be read")) +
                        pairAgain());
      break;
    }
    case Result::kNotSaved: sendText(507, kNotSaved); break;
    case Result::kNoMemory: sendText(507, "not enough free memory to read the saved rewrites"); break;
  }
}

bool Dashboard::readDevice(clients::DeviceKey& who) {
  WebServer& s = *ctx_.server;
  if (s.hasArg("mac")) {
    const String mac = s.arg("mac");
    who.hasMac = clients::parseMac(mac.c_str(), mac.length(), who.mac);
    if (!who.hasMac) sendText(400, "invalid MAC address");
    return who.hasMac;
  }
  const String ip = s.arg("ip");
  if (clients::parseIp(ip.c_str(), ip.length(), who.ip) && clients::deviceAddress(who.ip)) return true;
  sendText(400, "invalid IP");
  return false;
}

namespace {

// What went wrong, for both routes; kFull has its own text there.
int deviceError(clients::DeviceStatus st, bool storage, const char*& text) {
  using clients::DeviceStatus;
  switch (st) {
    case DeviceStatus::kUnknown: text = "unknown device: it has not asked for a name yet"; return 404;
    case DeviceStatus::kShared:
      text = "several devices share this hardware address (a repeater?): use the IP address";
      return 400;
    case DeviceStatus::kNotLoaded: text = storage ? kDevicesNotLoaded : kNoStorage; return 507;
    case DeviceStatus::kNoMemory: text = "not saved: not enough free memory"; return 507;
    default: text = kNotSaved; return 507;
  }
}

}  // namespace

void Dashboard::handleBan() {
  if (!guard(Access::kAuth)) return;
  if (!mayEdit()) return;
  clients::DeviceKey who;
  if (!readDevice(who)) return;
  bool banned = false;
  const clients::DeviceStatus st = ctx_.clients->toggleBan(who, banned);
  if (st == clients::DeviceStatus::kOk) {
    sendText(200, banned ? "banned" : "unbanned");
  } else if (st == clients::DeviceStatus::kFull) {
    sendText(409, "ban list full (" + String(clients::DeviceList::kMaxBans) + "): unban a client first");
  } else {
    const char* text;
    const int code = deviceError(st, storageOk(), text);
    if (code == 507) ctx_.log->log(LogLevel::kError, kTag, "ban: %s", text);
    sendText(code, text);
  }
}

void Dashboard::handleDevice() {
  if (!guard(Access::kAuth)) return;
  if (!mayEdit()) return;
  clients::DeviceKey who;
  if (!readDevice(who)) return;
  WebServer& s = *ctx_.server;
  const String given = s.arg("name"), type = s.arg("type");
  char name[clients::kMaxNameBytes + 1];
  size_t len = 0;
  clients::DeviceType t = clients::DeviceType::kNone;
  if (!s.hasArg("name")) {
    sendText(400, "name is missing");
    return;
  }
  if (!clients::parseDeviceName(given.c_str(), given.length(), name, len)) {
    sendText(400, "a name has up to " + String(clients::kMaxNameChars) +
                      " characters, and no line breaks or invisible characters");
    return;
  }
  if (!clients::parseDeviceType(type.c_str(), type.length(), t)) {
    sendText(400, "unknown device type");
    return;
  }
  const clients::DeviceStatus st = ctx_.clients->setName(who, name, len, s.hasArg("type") ? &t : nullptr);
  if (st == clients::DeviceStatus::kOk) {
    sendText(200, "ok");
  } else if (st == clients::DeviceStatus::kFull) {
    sendText(409, "device list full (" + String(clients::DeviceList::kMaxNamed) + "): remove a name first");
  } else {
    const char* text;
    const int code = deviceError(st, storageOk(), text);
    if (code == 507) ctx_.log->log(LogLevel::kError, kTag, "device name: %s", text);
    sendText(code, text);
  }
}

// The way out while the stored bans or names can't be read: edits are refused until then.
void Dashboard::handleDevicesReset(bool bans) {
  if (!guard(Access::kAuth)) return;
  if (!mayEdit()) return;
  if (!storageOk()) {
    sendText(507, kNoStorage);
    return;
  }
  const String what = bans ? "bans" : "device names";
  bool readable = false;
  clients::DeviceStatus st = clients::DeviceStatus::kNotNeeded;
  const bool begun = startAgain([&]() {
    st = ctx_.clients->startAgain(bans, readable);
    return st == clients::DeviceStatus::kOk && !readable;
  });
  if (!begun) return;
  if (st == clients::DeviceStatus::kNotNeeded) {
    sendText(409, "not needed: the saved " + what + " were read completely");
  } else if (st == clients::DeviceStatus::kOk) {
    sendText(200, readable ? "the saved " + what + " could be read completely this time; none is lost"
                           : "started again with the " + what + " that could be read; the rest is lost" +
                                 pairAgain());
  } else {
    const char* text;
    const int code = deviceError(st, storageOk(), text);
    sendText(code, text);
  }
}

void Dashboard::handlePause() {
  if (!guard(Access::kAuth)) return;
  const long secs = ctx_.server->arg("s").toInt();
  if (secs < 0 || secs > 86400) {
    sendText(400, "pause must be 0..86400 s");
    return;
  }
  ctx_.clients->pause(static_cast<uint32_t>(secs));
  String msg = secs ? "blocking paused" : "blocking paused until resumed";
  if (ctx_.profiles->store().size()) msg += "; the limits of profiles stay on";
  sendText(200, msg);
}

void Dashboard::handleBlocklistSettings() {
  if (!guard(Access::kAuth)) return;
  if (!mayEdit()) return;
  WebServer& s = *ctx_.server;
  // Checked before the URL is saved: a different URL replaces the list.
  uint8_t h = 0, m = 0;
  if (s.hasArg("t")) {
    String t = s.arg("t");
    t.trim();
    if (!util::parseHhMm(t.c_str(), h, m)) {
      sendText(400, "time must be HH:MM");
      return;
    }
  }
  if (s.hasArg("u")) {
    const auto result = ctx_.blocklist->setUrl(s.arg("u"));
    if (result == app::BlocklistManager::SetUrl::kInvalid) {
      const char* why = "invalid URL";
      config::validBlocklistUrl(s.arg("u").c_str(), s.arg("u").length(), &why);
      sendText(400, why);
      return;
    }
    if (result == app::BlocklistManager::SetUrl::kNoStorage) {
      sendText(507, kNoStorage);
      return;
    }
    if (result == app::BlocklistManager::SetUrl::kNotSaved) {
      sendText(500, "could not save the list URL; nothing changed");
      return;
    }
  }
  if (s.hasArg("t") && !ctx_.blocklist->setTime(h, m)) {
    sendText(500, s.hasArg("u") ? "the list URL is saved, but the time could not be saved"
                                : "could not save the time; nothing changed");
    return;
  }
  sendText(200, "saved");
}

// Uploads: the auth check runs once at UPLOAD_FILE_START (before any data is written).
void Dashboard::handleListUpload() {
  HTTPUpload& u = ctx_.server->upload();
  static File file;
  // Ends the upload's hold on flash and on updates. Safe to repeat.
  const auto drop = [&]() {
    if (file) file.close();
    LittleFS.remove(kUploadTmp);
    ctx_.blocklist->endUpload();
  };
  switch (u.status) {
    case UPLOAD_FILE_START: {
      const Check c = check(Access::kAuth);
      uploadAuthorized_ = c.ok;
      uploadResult_ = c.ok ? "upload incomplete" : c.message;
      uploadSaved_ = true;
      if (!uploadAuthorized_) {
        rejectUpload(c);
        break;
      }
      uploading_.store(true);
      uploadLimit_.start(ctx_.server->client().fd());
      uploadProgress();
      if (!storageOk()) {
        uploadResult_ = kNoStorage;
        break;
      }
      // Without the lock the file is read and dropped: browsers don't show a reply that
      // comes before they have sent the whole request.
      if (!ctx_.blocklist->beginUpload()) {
        uploadResult_ = "update in progress: try again in a few minutes";
        break;
      }
      uploadProgress();  // checking two large lists takes a while
      file = LittleFS.open(kUploadTmp, "w");
      if (!file) {
        drop();
        uploadResult_ = "cannot write to flash";
      }
      break;
    }
    case UPLOAD_FILE_WRITE:
      if (!uploadAuthorized_) break;
      if (uploadLimit_.over()) {
        drop();
        uploadTimedOut();
        break;
      }
      uploadProgress();  // the whole upload runs inside one handleClient() call
      if (file && pacedWrite([&] { return file.write(u.buf, u.currentSize); }) != u.currentSize) {
        drop();  // the rest of the file is only read and discarded: let updates run
        uploadResult_ = "not enough flash";
      }
      break;
    case UPLOAD_FILE_END:
      if (!uploadAuthorized_) break;
      if (file) {
        file.close();
        uploadProgress();  // checking and loading a large list takes a while
        uploadLimit_.pause();
        const update::UpdateReport r = ctx_.blocklist->installUpload(kUploadTmp, uploadSaved_);
        uploadLimit_.resume();
        uploadResult_ = String(update::updateStatusName(r.status)) + ": " + r.detail;
        if (!uploadSaved_) uploadResult_ += "; not saved, a restart may replace it";
      }
      drop();
      break;
    case UPLOAD_FILE_ABORTED:
      drop();
      uploadTimedOut();
      uploadLimit_.stop();
      if (uploadAuthorized_) uploadResult_ = "upload aborted";  // else keep the refusal
      break;
  }
}

// An upload that fails its auth check (or runs out of time) is answered and closed at once. Reading (and
// discarding) the rest would let anyone without a login trickle a multipart body for
// as long as they like, holding the single web task; before the 2026-11 review it also
// fed both watchdogs on every chunk, so nothing ever ended it.
void Dashboard::rejectUpload(const Check& c) {
  uploadLimit_.stop();  // before the socket is closed
  // Reaches the client only if endSlowUpload() hasn't shut the reading down: after that write() sends
  // nothing.
  NetworkClient& client = ctx_.server->client();
  client.printf(
      "HTTP/1.1 %d %s\r\nContent-Type: text/plain\r\nContent-Length: %u\r\nConnection: close\r\n\r\n%s",
      c.code,
      c.code == 429   ? "Too Many Requests"
      : c.code == 408 ? "Request Timeout"
      : c.code == 401 ? "Unauthorized"
                      : "Forbidden",
      static_cast<unsigned>(strlen(c.message)), c.message);
  client.stop();  // the library's next read returns 0: the upload is aborted
}

bool Dashboard::uploadTimedOut() {
  owner_.dropped();  // also called when an upload broke off; a done handler logs in again
  if (!uploadAuthorized_ || !uploadLimit_.over()) return false;
  uploadAuthorized_ = false;  // whatever still comes is ignored
  ctx_.log->log(LogLevel::kWarn, kTag, "%s", kUploadTooSlow);
  rejectUpload({false, 408, kUploadTooSlow});
  return true;
}

void Dashboard::endSlowUpload() {
  // Only the reading: the web task closes the socket. The library takes the connection for gone
  // then, so the client usually gets no answer.
  uploadLimit_.watch([](int fd) { lwip_shutdown(fd, SHUT_RD); });
}

bool Dashboard::uploadDoneAllowed() {
  uploadLimit_.stop();
  const bool started = uploadAuthorized_;
  uploadAuthorized_ = false;
  if (!guard(Access::kAuth)) return false;  // sends the proper 401/403/429
  if (!started) {
    sendText(400, "no file received");
    return false;
  }
  return true;
}

void Dashboard::handleListUploadDone() {
  if (!uploadDoneAllowed()) return;
  const int ok = uploadSaved_ ? 200 : 500;  // the page shows anything but 2xx as a problem
  sendText(uploadResult_.startsWith("updated") ? ok : storageOk() ? 400 : 507, uploadResult_);
}

// Storage that couldn't be mounted at boot is never formatted without this. The format
// happens at the next start, and only if the storage can't be mounted then either.
void Dashboard::handleStorageReset() {
  if (!guard(Access::kAuth)) return;
  if (storageOk()) {
    sendText(409, "the storage works; nothing was erased");
    return;
  }
  if (!mayRestart()) return;
  if (!diag::allowStorageFormat(*ctx_.kv)) {
    sendText(500, "could not save the request; nothing changed");
    return;
  }
  ctx_.log->log(LogLevel::kWarn, kTag, "the owner asked for empty storage");
  sendText(200, "restarting; if the storage still can't be read, it starts empty");
  saveAndRestart("Empty storage (dashboard)");
}

void Dashboard::wrongFirmwareFile() {
  Update.abort();
  firmware_.refuse(400, update::notFirmwareText(firmware_.head.kind()));
  ctx_.log->log(LogLevel::kWarn, "ota", "firmware upload refused: not an update for this board");
}

void Dashboard::firmwareFailed() {
  const uint8_t e = Update.getError();
  ctx_.log->log(LogLevel::kWarn, "ota", "firmware upload failed: %s", Update.errorString());
  if (e == UPDATE_ERROR_MAGIC_BYTE || e == UPDATE_ERROR_SPACE || e == UPDATE_ERROR_SIZE)
    wrongFirmwareFile();
  else if (e == UPDATE_ERROR_READ || e == UPDATE_ERROR_ACTIVATE)  // its checksum is wrong
    firmware_.refuse(400, "The file didn't arrive completely, or it is damaged. Nothing changed; try again.");
  else
    firmware_.refuse(507, "Couldn't write the update. Your current version keeps running.");
}

void Dashboard::checkSignature() {
  static_assert(update::validTarget(FW_TARGET), "FW_TARGET in platformio.ini");
  const update::SigningKeys& keys = platform::signingKeys();
  if (!keys.any()) {
    ctx_.log->log(LogLevel::kInfo, "ota", "this build has no signing keys: any firmware is accepted");
    return;
  }
  platform::EcdsaVerifier verifier;
  const uint32_t t0 = millis();
  const update::Signature found = firmware_.file.check(keys, verifier);
  const bool project = found == update::Signature::kMain || found == update::Signature::kSpare;
  ctx_.log->log(LogLevel::kInfo, "ota", "signature: %s %s %s (%lu ms)",
                found == update::Signature::kMain     ? "main key,"
                : found == update::Signature::kSpare  ? "spare key,"
                : found == update::Signature::kFailed ? "couldn't be checked"
                                                      : "none of the project",
                firmware_.file.target(), firmware_.file.version(), static_cast<unsigned long>(millis() - t0));
  const char* problem =
      update::signatureProblem(found, firmware_.file, FW_TARGET, ctx_.version, firmware_.allow);
  if (problem) {
    Update.abort();
    firmware_.refuse(found == update::Signature::kFailed ? 507 : 400, problem);
    ctx_.log->log(LogLevel::kWarn, "ota", "firmware upload refused: %s", problem);
  } else if (!project) {
    ctx_.log->log(LogLevel::kWarn, "ota", "installed without a signature of the project, as asked");
  }
}

void Dashboard::dropFirmware() {
  Update.abort();
  firmware_ = update::FirmwareUpload{};
}

// Only receives and writes. Update.end(true), which makes the image the one that starts next, waits
// for handleFirmwareUploadDone(): until then a second file, a lost connection, an ended session
// or a power cut leaves the running version in place.
void Dashboard::handleFirmwareUpload() {
  HTTPUpload& u = ctx_.server->upload();
  if (u.status == UPLOAD_FILE_START) {
    const Check c = check(Access::kAuth);
    uploadAuthorized_ = c.ok;
    if (!uploadAuthorized_) {
      rejectUpload(c);
      return;
    }
    uploading_.store(true);
    uploadLimit_.start(ctx_.server->client().fd());
    ctx_.log->log(LogLevel::kInfo, "ota", "firmware upload: %s", u.filename.c_str());
    if (!firmware_.startFile()) {
      Update.abort();
      return;
    }
    firmware_.allow = update::parseAllow(ctx_.server->arg("allow").c_str());
    // It would be written over the version the board goes back to if this one doesn't work.
    if (ctx_.health && !ctx_.health->restartAllowed()) {
      firmware_.refuse(409, kBeingChecked);
      return;
    }
    if (!Update.begin(UPDATE_SIZE_UNKNOWN)) firmwareFailed();
  } else if (!uploadAuthorized_ && u.status != UPLOAD_FILE_ABORTED) {
    return;
  } else if (u.status == UPLOAD_FILE_WRITE) {
    if (uploadLimit_.over()) {
      Update.abort();
      uploadTimedOut();
      return;
    }
    // The whole upload (and each sector erase) runs inside one handleClient() call: a
    // 1.3 MB image over a weak link took longer than the 5 s task watchdog and panicked
    // the web task mid-upload (found on hardware, 2026-10-15).
    uploadProgress();
    if (firmware_.fault()) return;  // the rest of the request is only read
    // Judged before it is written; Update keeps the first 4 KB in RAM.
    const update::FileKind kind = firmware_.head.feed(u.buf, u.currentSize);
    if (kind != update::FileKind::kFirmware && kind != update::FileKind::kUnknown) {
      wrongFirmwareFile();
      return;
    }
    if (pacedWrite([&] { return Update.write(u.buf, u.currentSize); }) != u.currentSize) {
      firmwareFailed();
      return;
    }
    firmware_.file.feed(u.buf, u.currentSize);
  } else if (u.status == UPLOAD_FILE_END) {
    uploadProgress();
    firmware_.endFile();
  } else if (u.status == UPLOAD_FILE_ABORTED) {  // the last call of a request that failed
    dropFirmware();
    uploadTimedOut();
    uploadLimit_.stop();
  }
}

void Dashboard::handleFirmwareUploadDone() {
  if (!uploadDoneAllowed()) {
    dropFirmware();
    return;
  }
  if (firmware_.ready()) {
    uploadProgress();  // end() hashes and verifies the image before activating it
    checkSignature();
    if (firmware_.ready() && !Update.end(true)) firmwareFailed();
  }
  if (!firmware_.ready()) {
    const int status = firmware_.status();
    const char* text = firmware_.fault();
    dropFirmware();
    sendText(text ? status : 400, text ? text : "no file received");
    return;
  }
  ctx_.log->log(LogLevel::kInfo, "ota", "firmware OK");
  sendText(200, "firmware accepted; rebooting (rolls back if unhealthy)");
  saveAndRestart("firmware update (dashboard)");
}

// ---- settings file (config/backup.h) ----------------------------------------------

// Puts the rules, bans, names, permanent rewrites and profiles into `b`. A backup with half a list would
// replace the good one when it is imported: returns the names of those that can't be loaded completely.
// Rewrites, names and profiles that can't be read don't count: the file goes out without that
// section (b.rewrites, b.names or b.profiles is null), so an import leaves them alone.
String collectLists(const DashboardContext& ctx, config::Backup& b, bool& complete, bool& noMemory) {
  String missing;
  complete = true;
  rules::RuleStatus block, allow;
  const auto need = [&](bool ok, const char* what) {
    if (ok) return;
    missing += (complete ? "" : ", ") + String(what);
    complete = false;
  };
  need((b.blockRules = ctx.blocklist->completeRules(false, block)) != nullptr, "block rules");
  need((b.allowRules = ctx.blocklist->completeRules(true, allow)) != nullptr, "allow rules");
  clients::DeviceStatus bans, names;
  need((b.bans = ctx.clients->completeBans(bans)) != nullptr, "banned clients");
  b.names = ctx.clients->completeNames(names);
  need(b.names || names == clients::DeviceStatus::kNotLoaded, "device names");
  bool noRoom = false;
  b.rewrites = ctx.rewrites->permanent(noRoom);
  need(!noRoom, "rewrites");
  family::Status profiles;
  b.profiles = ctx.profiles->copy(&profiles);
  need(b.profiles != nullptr, "profiles");
  if (profiles == family::Status::kNotLoaded) b.profiles.reset();  // a part would lose limits
  noMemory = noRoom || profiles == family::Status::kNoMemory || bans == clients::DeviceStatus::kNoMemory ||
             names == clients::DeviceStatus::kNoMemory || block == rules::RuleStatus::kNoMemory ||
             allow == rules::RuleStatus::kNoMemory;
  return missing;
}

void collectSettings(const DashboardContext& ctx, config::Backup& b) {
  b.settings = *ctx.config;
  const app::BlocklistStatus bl = ctx.blocklist->status();
  if (bl.url != app::BlocklistManager::defaultUrl()) b.blocklistUrl = bl.url.c_str();  // "" = default
  b.blocklistHour = bl.hour;
  b.blocklistMinute = bl.minute;
}

void Dashboard::handleExport() {
  if (!guard(Access::kRead)) return;
  if (!storageOk()) {
    sendText(507, kNotExported);
    return;
  }
  util::TextBlock text(platform::kLargeMemory);
  String missing;
  bool complete, noMemory;
  String without;
  char file[64], looping[rules::kRewriteTextMax + 3] = "";
  {
    config::Backup b;
    missing = collectLists(ctx_, b, complete, noMemory);
    const auto leftOut = [&](bool there, const char* what) {
      if (!there) without += (without.length() ? ", " : "") + String(what);
    };
    leftOut(b.rewrites != nullptr, "rewrites");
    leftOut(b.names != nullptr, "device names");
    leftOut(b.profiles != nullptr, "profiles");
    collectSettings(ctx_, b);

    const time_t now = time(nullptr);
    struct tm tmv;
    localtime_r(&now, &tmv);
    char exported[24] = "";
    if (ctx_.clock->wallClockSynced()) {
      strftime(exported, sizeof(exported), "%Y-%m-%d %H:%M", &tmv);
      char stamp[16];
      strftime(stamp, sizeof(stamp), "%Y%m%d-%H%M", &tmv);
      snprintf(file, sizeof(file), "%s-settings-%s.json", ctx_.hostname, stamp);
    } else {
      snprintf(file, sizeof(file), "%s-settings.json", ctx_.hostname);
    }
    config::BackupMeta meta;
    meta.firmware = ctx_.version;
    meta.hostname = ctx_.hostname;
    meta.exported = exported;
    // Such a file would be refused on import. It can happen when a timed or removed rewrite
    // ended the chain of a permanent alias.
    if (complete && !(b.rewrites && b.rewrites->loopingAlias(0, looping, sizeof(looping)))) {
      text.reserve(config::backupTextSize(b));
      config::writeBackup(b, meta, text);
    }
  }  // the lists are freed here
  if (!complete) {
    ctx_.log->log(LogLevel::kError, kTag, "settings export refused: %s not loaded completely%s",
                  missing.c_str(), noMemory ? " (out of memory)" : "");
    if (noMemory) {
      sendText(507, "not exported: not enough free memory to load the " + missing);
      return;
    }
    sendText(507, "not exported: the " + missing +
                      " could not be loaded completely; restart the device and try again");
    return;
  }
  if (looping[0]) {
    sendText(409, String("not exported: the permanent rewrite of ") + looping +
                      " would loop without the other rewrites; change or remove it first");
    return;
  }
  if (!text.ok()) {
    sendText(507, "not exported: not enough free memory");
    return;
  }
  ctx_.server->sendHeader("Content-Disposition", String("attachment; filename=\"") + file + "\"");
  ctx_.server->sendHeader("Cache-Control", "no-store");
  if (without.length()) ctx_.server->sendHeader("X-Not-Exported", without);  // the page tells the owner
  sendBody(text.data(), text.size(), "application/json", false);
  ctx_.log->log(without.length() ? LogLevel::kWarn : LogLevel::kInfo, kTag,
                "settings exported (%u bytes)%s%s", static_cast<unsigned>(text.size()),
                without.length() ? ", without what can't be read: " : "", without.c_str());
}

// The file is collected in one PSRAM buffer (kMaxBackupBytes at most, sized from the
// request), then validated as a whole before anything changes.
void Dashboard::handleImportUpload() {
  HTTPUpload& u = ctx_.server->upload();
  switch (u.status) {
    case UPLOAD_FILE_START: {
      const Check c = check(Access::kAuth);
      uploadAuthorized_ = c.ok;
      importBuf_.reset();
      importStartMs_ = millis();
      importCap_ = importLen_ = 0;
      importError_ = nullptr;
      importErrorCode_ = 400;
      if (!c.ok) {
        rejectUpload(c);
        break;
      }
      uploading_.store(true);
      uploadLimit_.start(ctx_.server->client().fd());
      // The settings alone could be saved, but the owner would take the file for restored.
      if (!storageOk()) {
        importError_ = "the storage can't be read";
        importErrorCode_ = 507;
        break;
      }
      // The request size bounds the file (multipart adds a few hundred bytes).
      const int body = ctx_.server->clientContentLength();
      importCap_ = body > 0 && static_cast<size_t>(body) < config::kMaxBackupBytes ? static_cast<size_t>(body)
                                                                                   : config::kMaxBackupBytes;
      importBuf_ = platform::makeLargeBuffer(importCap_);
      if (!importBuf_) {
        importError_ = "not enough free memory for the file";
        importErrorCode_ = 507;
      }
      break;
    }
    case UPLOAD_FILE_WRITE:
      if (!uploadAuthorized_) break;
      if (uploadLimit_.over()) {
        importBuf_.reset();
        uploadTimedOut();
        break;
      }
      uploadProgress();
      if (importError_) break;
      if (u.currentSize > importCap_ - importLen_) {
        importError_ = "file too large for a settings file";
        importErrorCode_ = 413;
        importBuf_.reset();
        break;
      }
      memcpy(importBuf_.get() + importLen_, u.buf, u.currentSize);
      importLen_ += u.currentSize;
      break;
    case UPLOAD_FILE_END: break;
    case UPLOAD_FILE_ABORTED:
      importError_ = "upload aborted";
      importBuf_.reset();
      uploadTimedOut();
      uploadLimit_.stop();
      break;
  }
}

void Dashboard::handleImportDone() {
  if (!uploadDoneAllowed()) {
    importBuf_.reset();
    importLen_ = importCap_ = 0;
    return;
  }
  platform::LargeBuffer buf = std::move(importBuf_);
  const size_t len = importLen_;
  importLen_ = importCap_ = 0;
  if (importError_) {
    sendText(importErrorCode_, String("nothing changed: ") + importError_);
    return;
  }
  if (!mayEdit()) return;
  if (!buf || len == 0) {
    sendText(400, "no settings file received (or it is empty)");
    return;
  }
  const uint32_t started = millis();
  config::Backup b;
  char why[config::kMaxWhy];
  if (!config::parseBackup(reinterpret_cast<const char*>(buf.get()), len, *ctx_.config, b, why, sizeof(why),
                           platform::kLargeMemory)) {
    ctx_.log->log(LogLevel::kWarn, kTag, "settings import refused: %s", why);
    sendText(b.noMemory ? 507 : 400, String("nothing changed: ") + why);
    return;
  }
  buf.reset();
  const uint32_t checked = millis();

  // Apply. Settings first: if they can't all be saved, no other part is touched.
  const bool restart = b.hasSettings && config::requiresRestart(*ctx_.config, b.settings);
  if (restart && !mayRestart()) return;
  if (b.hasSettings && !config::save(*ctx_.kv, b.settings)) {
    // Key by key, so some may be stored already. They count from the next restart.
    sendText(500, "not all settings could be saved, and the rest of the file was left out");
    return;
  }
  String done, failed;  // what was imported, what could not be saved (and stays as it was)
  bool noMemory = false;
  auto part = [&](const String& what, bool saved = true) {
    String& to = saved ? done : failed;
    to += (to.length() ? ", " : "") + what;
  };
  if (b.hasSettings) part("settings");
  if (b.hasBlocklistUrl)  // validated
    part("blocklist URL",
         ctx_.blocklist->setUrl(String(b.blocklistUrl.c_str())) == app::BlocklistManager::SetUrl::kSaved);
  if (b.hasBlocklistTime) part("blocklist time", ctx_.blocklist->setTime(b.blocklistHour, b.blocklistMinute));
  const auto ruleList = [&](bool allow, const rules::RuleListPtr& list, rules::RuleStatus st) {
    const size_t n = list->count();
    noMemory |= st == rules::RuleStatus::kNoMemory;
    part(String(n) + (allow ? " allow rule" : " block rule") + (n == 1 ? "" : "s") +
             (st == rules::RuleStatus::kNoMemory ? ": not enough free memory" : ""),
         st == rules::RuleStatus::kOk);
  };
  if (b.hasBlockRules && b.hasAllowRules) {
    rules::RuleStatus block, allow;
    ctx_.blocklist->replaceRules(b.blockRules, b.allowRules, block, allow);
    ruleList(false, b.blockRules, block);
    ruleList(true, b.allowRules, allow);
  } else if (b.hasBlockRules) {
    ruleList(false, b.blockRules, ctx_.blocklist->replaceRules(false, b.blockRules));
  } else if (b.hasAllowRules) {
    ruleList(true, b.allowRules, ctx_.blocklist->replaceRules(true, b.allowRules));
  }
  if (b.hasBans) {
    const size_t n = b.bans->bans();
    const clients::DeviceStatus st = ctx_.clients->replaceBans(*b.bans);
    noMemory |= st == clients::DeviceStatus::kNoMemory;
    part(String(n) + " banned client" + (n == 1 ? "" : "s"), st == clients::DeviceStatus::kOk);
  }
  if (b.hasNames) {
    const size_t n = b.names->named();
    const clients::DeviceStatus st = ctx_.clients->replaceNames(*b.names);
    noMemory |= st == clients::DeviceStatus::kNoMemory;
    part(String(n) + " device name" + (n == 1 ? "" : "s"), st == clients::DeviceStatus::kOk);
  }
  size_t ended = 0;
  if (b.hasRewrites) {
    const size_t n = b.rewrites->size();
    bool noRoom = false;
    const bool saved = ctx_.rewrites->replacePermanent(*b.rewrites, ended, noRoom);
    noMemory |= noRoom;
    part(String(n) + " rewrite" + (n == 1 ? "" : "s") + (noRoom ? ": not enough free memory" : ""), saved);
  }
  String shared;
  if (b.hasProfiles) {
    const size_t n = b.profiles->size();
    const family::Status st = ctx_.profiles->replaceAll(*b.profiles);
    noMemory |= st == family::Status::kNoMemory;
    part(String(n) + " profile" + (n == 1 ? "" : "s"), st == family::Status::kOk);
    char first[clients::kMacText];
    const size_t some =
        st == family::Status::kOk ? family::sharedMacs(*b.profiles, ctx_.clients->devices(), first) : 0;
    if (some == 1)
      shared = String("; ") + first +
               " shares its hardware address with others: give it a profile on the Devices page";
    else if (some)
      shared = String("; ") + first + " and " + String(some - 1) +
               " more share their hardware address with others: give them a profile on the Devices page";
  }
  // Each part that could not be saved stays as it was, and is named first.
  String msg = failed.length() ? (noMemory ? "not saved" : kNotSaved) + (" (" + failed + ")") : String();
  if (done.length())
    msg += (msg.length() ? "; imported " : "imported ") + done;
  else
    msg += failed.length() ? "; nothing changed" : "the file has nothing to import";
  if (ended) msg += "; timed rewrites ended because they clashed or didn't fit: " + String(ended);
  if (b.ignoredKeys) msg += " (" + String(b.ignoredKeys) + " unknown entries skipped)";
  ctx_.log->log(failed.length() ? LogLevel::kError : LogLevel::kInfo, kTag,
                "settings import: %s (received in %u ms, checked in %u, applied in %u)", msg.c_str(),
                static_cast<unsigned>(started - importStartMs_), static_cast<unsigned>(checked - started),
                static_cast<unsigned>(millis() - checked));
  msg += shared;  // not in the log: who has a profile is nobody's business
  if (!b.hasSettings) {
    // 200 when a part was imported: the page then reloads what changed.
    sendText(failed.length() && !done.length() ? 507 : 200, msg);
    return;
  }
  const bool cpuChanged = ctx_.config->cpuMhz != b.settings.cpuMhz;
  *ctx_.config = b.settings;
  if (ctx_.applyLive) ctx_.applyLive(b.settings);  // also before a restart, as above
  if (restart) {
    sendText(200,
             msg + (cpuChanged ? "; restarting to apply CPU speed" : "; restarting to apply DNS settings"));
    saveAndRestart("settings imported (dashboard)");
  }
  sendText(200, msg);
}

}  // namespace web
