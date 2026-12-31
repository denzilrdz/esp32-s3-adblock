#pragma once
// Owns everything blocklist-related on the device: the live index (PSRAM or
// file-backed), the matcher used by the DNS policy, custom block/allow rules, the
// 02:00 local-time scheduler and the updater. loop() runs in the maintenance task.

#include <Arduino.h>

#include <atomic>

#include "blocklist/index.h"
#include "blocklist/matcher.h"
#include "hal/clock.h"
#include "hal/file_system.h"
#include "hal/http_client.h"
#include "hal/kv_store.h"
#include "hal/logger.h"
#include "hal/random.h"
#include "platform/rtos.h"
#include "platform/watchdog.h"
#include "rules/rule_store.h"
#include "sched/daily_scheduler.h"
#include "update/list_origin.h"
#include "update/list_source.h"
#include "update/updater.h"
#include "util/held_lock.h"

namespace app {

struct BlocklistStatus {
  uint32_t entries = 0;
  int64_t buildTime = 0;
  bool inMemory = false;
  bool timeSynced = false;
  int64_t lastAttempt = 0;  // unix seconds, 0 = never
  bool lastOk = false;
  String lastResult = "never";
  uint32_t lastSuccessDate = 0;  // yyyymmdd
  uint8_t hour = 2;
  uint8_t minute = 0;
  update::ListSource source = update::ListSource::kUrl;
  bool downloading = false;  // or about to
  String from;               // the URL the loaded list came from, "" = uploaded or unknown
  String url;
};

// The part of BlocklistStatus that GET /api/health needs, without its Strings: the
// public endpoint must not allocate per request.
struct BlocklistHealth {
  uint32_t entries = 0;
  bool inMemory = false;
  bool loading = false;  // on its way into memory
  bool timeSynced = false;
  int64_t buildTime = 0;
  int64_t lastAttempt = 0;
  bool lastOk = false;
  uint32_t lastSuccessDate = 0;
  const char* lastResult = "never";  // update::updateStatusCode() or "never" (static strings)
  int32_t nextRunInMin = -1;         // -1 while the clock isn't synced or `uploaded`
  int64_t leftUploadAt = 0;          // update::ListSourceState::leftUploadAt()
  bool uploaded = false;             // an uploaded list: no scheduled updates
};

class BlocklistManager final : public update::IListInstaller {
 public:
  static constexpr size_t kMaxRules = rules::RuleStore::kMaxRules;

  BlocklistManager(hal::IFileSystem& fs, hal::IHttpClient& http, hal::IKeyValueStore& kv,
                   const hal::IClock& clock, hal::IRandom& random, hal::ILogger& log,
                   blocklist::ProgressFn tick = nullptr);

  // The callback for long checks and loads: must feed the watchdog and block briefly.
  void setProgress(blocklist::ProgressFn tick);

  // Boot: recover files, load the list and the custom rules. Without `withRules` those stay
  // on flash, unused, until reloadRules() or the first edit, import or export.
  // Without `storage` (it can't be read, but may be fine at the next start) there are no
  // lists, downloads or uploads, and NVS keeps saying where the list on it comes from.
  void begin(bool withRules, bool storage);
  void loop();  // maintenance task: run the daily update when due

  const blocklist::Matcher& matcher() const { return matcher_; }

  // IListInstaller
  void prepareSwap() override;
  bool install(const char* path, const blocklist::Header& header) override;
  bool hasActiveList() override;
  bool matchesActiveList(uint32_t crc) override;

  // A dashboard upload (web task only). beginUpload() keeps updates out and frees flash,
  // before anything is written to update::Paths::upload; false: an update is running, or no storage.
  // After it, call endUpload() on every way out (harmless when repeated or not begun).
  bool beginUpload();
  // On success the uploaded list stays until requestUpdate() or a different URL.
  // `sourceSaved` = false: installed, but a restart won't know that it was uploaded.
  update::UpdateReport installUpload(const char* path, bool& sourceSaved);  // between the two
  // Also requests an update if no list is left, and ends "uploaded" if that list isn't live
  // any more (a failed install went back to the backup).
  void endUpload();
  void requestUpdate();  // back to the URL's list, downloaded by the maintenance task
  // "" = the built-in default list. A different URL requests an update.
  // kNotSaved: NVS write failed, old URL kept. kNoStorage: a different URL while the storage can't
  // be read, old URL kept: the download would replace an uploaded list once the storage is back.
  enum class SetUrl { kSaved, kInvalid, kNotSaved, kNoStorage };
  SetUrl setUrl(const String& url);
  static const char* defaultUrl();
  bool setTime(uint8_t hour, uint8_t minute);  // false: not saved, the old time stays

  // Custom rules (`allow` selects the allowlist), see rules/rule_store.h. Domains are
  // normalised/validated. Web task only: a change waits for flash.
  rules::RuleStatus addRule(bool allow, const String& domain);
  rules::RuleStatus removeRule(bool allow, const String& domain);
  // Import: `next` in PSRAM, without duplicates.
  rules::RuleStatus replaceRules(bool allow, const rules::RuleListPtr& next);
  // The same for both, which needs no memory for the old lists.
  void replaceRules(const rules::RuleListPtr& block, const rules::RuleListPtr& allow,
                    rules::RuleStatus& blockStatus, rules::RuleStatus& allowStatus);
  // RuleStore::reload(). `giveUp`: a damaged file of timed rules may be replaced.
  rules::RuleStatus reloadRules(bool giveUp, bool& gaveUp);
  // Export: null if the list can't be read, or no memory (`why`).
  rules::RuleListPtr completeRules(bool allow, rules::RuleStatus& why);
  rules::RuleListPtr rules(bool allow) const { return rules_.list(allow); }
  bool lastingRule(bool allow, const String& domain) const;  // in that list, not a timed one
  rules::RuleProblems ruleProblems() const { return rules_.problems(); }
  // Allow rules that end by themselves. `thisRunOnly`: no clock yet, so a restart ends it.
  rules::RuleStatus addTimedAllow(const String& domain, uint32_t seconds, bool& thisRunOnly);
  bool timedAllows(util::Block<rules::TimedAllowView>& out) const { return rules_.timedAllows(out); }
  // Starts and ends them. Not in the maintenance task, which a download keeps busy for minutes.
  void tickTimedAllows() { rules_.tickTimed(); }
  void saveTimedAllows();  // maintenance task: the file follows
  // What the matcher says now, for GET /api/why.
  diag::WhyMatch explain(const char* name, size_t len, blocklist::MatchTrace& trace) const {
    return rules_.explain(name, len, trace);
  }

  BlocklistStatus status(bool includeSettings = true);
  BlocklistHealth health();

 private:
  bool load(const char* path, const blocklist::Header& header);
  uint32_t runDueUpdate();  // UpdateReport::checkMs, 0 if there was nothing to check
  void logCheckTime(uint32_t ms);
  void record(const update::UpdateReport& r);  // caller holds stateMutex_
  void publish(std::unique_ptr<blocklist::IIndex> index, bool inMemory, int64_t buildTime, uint32_t crc);
  void warnUnlessSaved(bool saved);  // not under stateMutex_: logging is slow
  static bool normalise(const String& in, String& out);

  hal::IFileSystem& fs_;
  hal::IKeyValueStore& kv_;
  const hal::IClock& clock_;
  hal::ILogger& log_;
  blocklist::ProgressFn tick_;
  blocklist::Limits limits_;
  blocklist::IndexHolder holder_;
  blocklist::Matcher matcher_;
  sched::DailyScheduler scheduler_;
  update::BlocklistUpdater updater_;
  // Live index metadata and scheduler state are protected by stateMutex_.
  bool inMemory_ = false;
  bool fileBacked_ = false;  // updateLock_ (or boot before tasks start)
  std::atomic<bool> loading_{false};
  int64_t buildTime_ = 0;
  uint32_t activeCrc_ = 0;
  uint32_t urlRevision_ = 0;
  update::ListSourceState source_;
  update::ListOrigin origin_;

  platform::LongLock updateLock_;                               // one update/upload at a time
  util::HeldLock<platform::LongLock> uploadLock_{updateLock_};  // web task: a whole upload
  bool storage_ = false;                                        // set by begin()
  uint32_t uploadCheckMs_ = 0;                                  // web task: logged by endUpload()
  platform::Mutex stateMutex_;                                  // status + scheduler
  // Held across a rule change and its save (web task and boot; the maintenance task only
  // tries it).
  platform::LongLock rulesLock_;
  platform::HalLock listsLock_;  // short, never across flash or logging: see RuleStore
  rules::RuleStore rules_;       // changes under rulesLock_
  String url_;
  uint8_t hour_ = 2, minute_ = 0;
  int64_t lastAttempt_ = 0;
  bool lastOk_ = false;
  const char* lastCode_ = "never";         // under stateMutex_; always a static string
  std::atomic<int32_t> nextRunInMin_{-1};  // refreshed by loop() (maintenance task)
  String lastResult_ = "never";
};

}  // namespace app
