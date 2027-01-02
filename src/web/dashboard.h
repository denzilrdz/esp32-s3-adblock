#pragma once
// Dashboard + REST API (runs in the web task). Security (ARCHITECTURE.md §9):
//  - every request: Host must be the device IP or <hostname>[.local] (DNS rebinding)
//  - only the page shell (/) is public: it holds no data and opens on a login form
//  - /api/login checks the password (PBKDF2 hash, per-client lockout) and sets an
//    HttpOnly, SameSite=Strict session cookie; every other /api route needs that
//    session (or Basic Auth, for scripts). No WWW-Authenticate challenge, so browsers
//    never pop up their own login box.
//  - /metrics and /api/summary (totals only) also open with the read-only key, which opens nothing else
//  - /api/pause opens with the pause key only, which opens nothing else
//  - every change is POST and also needs: X-Requested-With: adblock and a same-origin
//    Origin/Referer (CSRF). While the setup code is required, the data reads and
//    /api/password work, nothing else.

#include <WebServer.h>

#include <atomic>
#include <functional>

#include "app/blocklist_manager.h"
#include "app/clients.h"
#include "app/profiles.h"
#include "app/rewrites.h"
#include "auth/auth.h"
#include "auth/random_key.h"
#include "clients/device_finder.h"
#include "config/backup.h"
#include "config/config.h"
#include "diag/dns_check.h"
#include "diag/health.h"
#include "diag/history.h"
#include "diag/liveness.h"
#include "diag/ota_health.h"
#include "diag/query_log.h"
#include "diag/restart.h"
#include "diag/storage.h"
#include "follow/service.h"
#include "hal/clock.h"
#include "hal/kv_store.h"
#include "hal/logger.h"
#include "hal/random.h"
#include "help/help_desk.h"
#include "help/help_page.h"
#include "platform/psram.h"
#include "platform/rtos.h"
#include "tasks/dns_service.h"
#include "update/firmware_file.h"
#include "util/upload_limit.h"
#include "util/write_pacer.h"
#include "web/bounded_route.h"

namespace web {

// Where the page looks for updates (UPDATE_BASE_URL, dashboard.cpp).
const char* updateBaseUrl();

// What GET /api/health reads besides the DNS service and blocklist: values measured
// elsewhere (the maintenance task, once a minute) or once at boot. Atomics: written by
// one task, read by the web task.
struct HealthSources {
  std::atomic<bool> fsKnown{false};
  std::atomic<uint32_t> fsUsedPct{0};
  std::atomic<uint32_t> fsFreeBytes{0};  // LittleFS (6 MB partition: fits 32 bits)
  std::atomic<uint32_t> droppedRise{0};  // udpDropped + rateLimited over the last 10 min
  std::atomic<uint32_t> wifiReconnects{0};
  std::atomic<bool> wifiWeak{false};                     // diag::WifiSignal, measured by the Wi-Fi supervisor
  uint32_t bootCount = 0;                                // set once in setup()
  uint32_t crashCount = 0;                               // set once in setup()
  bool otaRolledBack = false;                            // set once in setup()
  diag::StorageState storage = diag::StorageState::kOk;  // set once in setup()
  // A new image still being verified: read from flash once at boot, cleared when it is
  // marked valid (reading otadata per request would stall the DNS core's flash cache).
  std::atomic<bool> otaPending{false};
  // Any restart while it is on trial makes the bootloader go back to the previous version. So
  // everything that restarts because somebody asked for it asks here first, before it saves
  // anything. Faults of the new image don't ask: then going back is right.
  bool restartAllowed() const { return !otaPending.load(); }
  const diag::LivenessMonitor* liveness = nullptr;
  const char* build = "";
};

struct DashboardContext {
  WebServer* server = nullptr;
  app::ClientTable* clients = nullptr;
  app::BlocklistManager* blocklist = nullptr;
  app::RewriteManager* rewrites = nullptr;
  app::ProfileManager* profiles = nullptr;
  app::DnsService* dns = nullptr;
  diag::QueryLog* queryLog = nullptr;       // never null once set up; may be unavailable
  diag::History* history = nullptr;         // the same
  help::HelpDesk* help = nullptr;           // null: no memory for it at boot
  clients::DeviceFinder* finder = nullptr;  // null: no memory for it at boot
  diag::DnsCheck* check = nullptr;          // null: no memory for its lock at boot
  follow::Service* follow = nullptr;        // null: no memory for its lock at boot
  auth::PasswordStore* passwords = nullptr;
  auth::LoginGuard* logins = nullptr;
  auth::SessionStore* sessions = nullptr;
  auth::ReadKey* readKey = nullptr;
  auth::PauseKey* pauseKey = nullptr;
  auth::LoginGuard* keyLogins = nullptr;  // for wrong keys of these two
  hal::IRandom* random = nullptr;
  const diag::RestartInfo* restart = nullptr;  // read once at boot
  config::AppConfig* config = nullptr;
  config::StaticIpTrial* ipTrial = nullptr;
  hal::IKeyValueStore* kv = nullptr;
  hal::ILogger* log = nullptr;
  const hal::IClock* clock = nullptr;
  const char* hostname = "";
  const char* version = "";
  HealthSources* health = nullptr;                          // GET /api/health extras (null: left at defaults)
  std::function<void(const config::AppConfig&)> applyLive;  // timezone, log level, query log
  std::function<void()> beforeRestart;                      // saves what would be lost; may take a second
  std::function<void()> alive;  // web task progress during long uploads (software watchdog)
  std::function<bool(util::CivilTime&)> nextReboot;  // scheduled reboot, local time
#ifdef ADBLOCK_SELFTEST
  std::function<void(const String&)> selftest;  // POST /api/selftest?hang=<what>
#endif
};

// What a settings file and a follower get (dashboard.cpp): the rules, bans, names, permanent rewrites
// and profiles go into `b`. Returns the names of those that can't be loaded completely.
String collectLists(const DashboardContext& ctx, config::Backup& b, bool& complete, bool& noMemory);
void collectSettings(const DashboardContext& ctx, config::Backup& b);

constexpr const char* kBeingChecked =
    "the new firmware is still being checked, so nothing was changed; try again in a few minutes";  // with
                                                                                                    // 409
constexpr const char* kNoStorage = "the storage can't be read; nothing changed";  // with 507

class Dashboard {
 public:
  explicit Dashboard(const DashboardContext& ctx) : ctx_(ctx) {}
  void begin();
  // Another task, every few seconds: ends an upload that takes too long (util::UploadLimit).
  void endSlowUpload();
  // Another task: an upload is arriving or being applied. The web task ends that after every request.
  bool uploading() const { return uploading_.load(); }
  void requestEnded() {
    uploading_.store(false);
    owner_.requestEnded(millis());
  }
  // Web task, after each request: takes over what the main blocker has sent (follow::Follower).
  void followTick();
  // Another task: the owner has used this image's dashboard (evidence for diag::otaVerdict()).
  bool ownerAnswered() const { return owner_.seen(); }

 private:
  // kRead: logged in, any method, also during setup (GET /api/stats, /api/config).
  // kReadKey: the same, or the read-only key. Only for answers without devices, names and settings.
  // kPauseKey: the pause key and nothing else. A login doesn't count: a browser adds that by itself.
  // kAuth / kAuthDuringSetup: logged in, POST + CSRF checks; only the latter during setup.
  // kHelp: the help page (lib/core/help), while the owner has it on; without a login, from this
  // network only. kHelpPost: the same with the POST + CSRF checks.
  enum class Access { kPublic, kRead, kReadKey, kPauseKey, kAuth, kAuthDuringSetup, kHelp, kHelpPost };
  struct Check {
    bool ok;
    int code;
    const char* message;
    uint32_t retryAfter = 0;  // seconds, for a 429
  };

  Check check(Access access);
  Check postChecks();                                            // POST, CSRF header, Origin/Referer
  Check verifyPassword(const String& user, const String& pass);  // lockout + PBKDF2
  Check verifyKey(auth::RandomKey& key, const char* given, const char* name);
  bool hasSession();
  bool guard(Access access);   // sends the error response itself
  bool reply(const Check& c);  // false: sent c's error response (with Retry-After on 429)
  // A multipart "done" handler: the upload callback checked auth at UPLOAD_FILE_START,
  // but only runs for requests that carry a file part, so a stale flag from an earlier
  // upload must never stand in for this request's own check. Consumes the flag.
  bool uploadDoneAllowed();
  void rejectUpload(const Check& c);  // answers 401/403/408/429 and closes the connection
  // In an upload callback, once nothing of the upload is left. True: too late, 408 was sent.
  bool uploadTimedOut();
  void wrongFirmwareFile();
  void dropFirmware();    // the request is over: nothing of it is left
  void checkSignature();  // of the complete file, before it is activated
  void firmwareFailed();  // notes the reason Update has for handleFirmwareUploadDone()
  // Registers a route that refuses oversized bodies (web/bounded_route.h).
  void route(const char* uri, HTTPMethod method, std::function<void()> fn,
             std::function<void()> upload = nullptr, int maxBody = BoundedRoute::kMaxBody);
  void sendText(int code, const String& text);
  void sendVersionedHeaders();
  bool mayRestart();                     // false: refused and answered (restartAllowed())
  void saveAndRestart(const char* why);  // after the answer was sent
  bool storageOk() const { return !ctx_.health || ctx_.health->storage == diag::StorageState::kOk; }
  // follow::Service::startAgain(). False: refused and answered.
  bool startAgain(const std::function<bool()>& start);
  const char* pairAgain() const { return ctx_.follow ? ctx_.follow->pairAgain() : ""; }
  bool mayEdit();         // false: this board follows another one; refused and answered
  void uploadProgress();  // feeds both watchdogs while one upload runs in handleClient()
  template <typename Write>
  size_t pacedWrite(Write write);  // an upload's flash write, after a rest (util::WritePacer)
  // Sends a body in TCP-sized pieces under one deadline (slow clients can't hold the task).
  void sendBody(const char* data, size_t len, const char* type, bool progmem);
  void sendWithRules(const String& json);  // an unfinished object: adds the rules and "}"
  template <typename Write>
  void sendPieces(size_t len, const char* type, Write write);

  void handleStats();
  void handleStatsSettings();
  void handleHealth();
  diag::HealthInput healthInput();
  void handleMetrics();  // dashboard_metrics.cpp
  void handleSummary();  // dashboard_metrics.cpp
  // dashboard_keys.cpp: the read-only key, or with `pause` the pause key
  auth::RandomKey& keyFor(bool pause);
  void handleKeyNew(bool pause);
  void handleKeyRemove(bool pause);
  void handlePauseState();
  void handlePauseSet();
  void sendTotals(const platform::LargeBuffer& text, size_t len, const char* type);
  void handleGetConfig();
  void handleSetConfig();
  void handleLogin();
  void handleLogout();
  void handlePassword();
  void handleRule(bool add);
  // `seconds` 0: for good. Returns the HTTP status, with what to tell the owner.
  int addAllowRule(const String& domain, uint32_t seconds, uint32_t client, String& msg);
  int ruleAnswer(rules::RuleStatus st, bool timed, bool add, String& msg) const;
  void handleRulesLoad();
  void handleRewrite(bool add);
  void handleRewritesReset();
  void handleBan();
  void handleDevice();
  void handleDevicesReset(bool bans);
  bool readDevice(clients::DeviceKey& who);  // ip= or mac=; false: answered
  void handlePause();
  // dashboard_family.cpp
  void handleProfiles();
  void handleProfileSet();
  void handleProfileRemove();
  void handleProfilePause();
  void handleProfileDevice();
  void handleProfilesReset();
  bool readProfileId(uint8_t& id, String& was, const char*& expected);
  bool profilesWritable();  // logged in and storage there, else answered
  void sendProfileError(family::Status st, const char* why = nullptr);
  void handleWhy();  // dashboard_why.cpp
  // After an allow rule was set: what applies to the name now. "" if no query can ask for it.
  String allowedText(const String& domain, uint32_t client);  // dashboard_why.cpp
  void handleCheckStart();                                    // dashboard_check.cpp
  void handleCheck();                                         // dashboard_check.cpp
  // dashboard_follow.cpp
  class FollowBoard;
  void sendSaid(const follow::Said& said);
  void handleFollow();
  void handleFollowKey();
  void handleFollowKeyRemove();
  void handleFollowStart();
  void handleFollowStop();
  void handleFollowNow();
  void handleFollowPull();
  // dashboard_help.cpp
  bool helpOn() const;
  size_t helpWaiting() const;
  void sendReply(const help::Reply& r);
  void handleHelp();
  void handleHelpState();
  void handleHelpPause();
  void handleHelpAsk();
  void handleHelpRequests();
  void handleHelpAnswer();
  void handleHelpClear();
  void handleLog();       // dashboard_log.cpp
  void handleLogClear();  // dashboard_log.cpp
  void handleHistory();   // dashboard_history.cpp
  void handleStorageReset();
  void handleBlocklistSettings();
  void handleListUpload();
  void handleListUploadDone();
  void handleFirmwareUpload();
  void handleFirmwareUploadDone();
  void handleExport();
  void handleImportUpload();
  void handleImportDone();

  DashboardContext ctx_;
  bool uploadAuthorized_ = false;
  std::atomic<bool> uploading_{false};
  diag::OwnerAnswered owner_;  // evidence that a new image works
  String uploadResult_;
  update::FirmwareUpload firmware_;  // the request being received
  bool uploadSaved_ = true;          // false: list installed, but NVS couldn't record the upload
  platform::HalLock uploadLock_;
  // For every upload. The largest, a list of 900k names, is 3.9 MB: 13 KB/s are enough for it, 6 KB/s
  // for the firmware. The same list took under 2 minutes on the board.
  util::UploadLimit uploadLimit_{*ctx_.clock, uploadLock_, 5 * 60 * 1000};
  util::WritePacer pacer_;
  platform::LargeBuffer importBuf_;  // settings file being uploaded (PSRAM)
  size_t importCap_ = 0, importLen_ = 0;
  uint32_t importStartMs_ = 0;
  const char* importError_ = nullptr;  // set when the upload can't be kept...
  int importErrorCode_ = 400;          // ...with this HTTP status
};

}  // namespace web
