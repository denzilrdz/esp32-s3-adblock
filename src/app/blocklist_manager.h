#pragma once
// Owns everything blocklist-related on the device: the live index (PSRAM or
// file-backed), the matcher used by the DNS policy, custom block/allow rules, the
// 02:00 local-time scheduler and the updater. loop() runs in the maintenance task.

#include <Arduino.h>

#include <atomic>
#include <string>
#include <vector>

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
#include "rules/rule_list.h"
#include "sched/daily_scheduler.h"
#include "update/list_source.h"
#include "update/updater.h"
#include "util/held_lock.h"
#include "util/safe_file.h"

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
  String url;
  size_t customBlock = 0;
  size_t customAllow = 0;
};

// The part of BlocklistStatus that GET /api/health needs, without its Strings: the
// public endpoint must not allocate per request.
struct BlocklistHealth {
  uint32_t entries = 0;
  bool inMemory = false;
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
  static constexpr size_t kMaxRules = 1000;

  BlocklistManager(hal::IFileSystem& fs, hal::IHttpClient& http, hal::IKeyValueStore& kv,
                   const hal::IClock& clock, hal::IRandom& random, hal::ILogger& log,
                   blocklist::ProgressFn tick = nullptr);

  // The callback for long checks and loads: must feed the watchdog and block briefly.
  void setProgress(blocklist::ProgressFn tick);

  void begin();  // boot: recover files, load the list and custom rules
  void loop();   // maintenance task: run the daily update when due

  const blocklist::Matcher& matcher() const { return matcher_; }

  // IListInstaller
  void prepareSwap() override;
  bool install(const char* path, const blocklist::Header& header) override;
  bool hasActiveList() override;
  bool matchesActiveList(uint32_t crc) override;

  // A dashboard upload (web task only). beginUpload() keeps updates out and frees flash,
  // before anything is written to update::Paths::upload; false: an update is running.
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
  enum class SetUrl { kSaved, kInvalid, kNotSaved };  // kNotSaved: NVS write failed, old URL kept
  SetUrl setUrl(const String& url);
  static const char* defaultUrl();
  void setTime(uint8_t hour, uint8_t minute);

  // Custom rules (`allow` selects the allowlist). Domains are normalised/validated. A
  // change applies only once it is on flash: kNotSaved leaves both lists as they were, and
  // so does kNotLoaded (the file could not be read at boot, nor now).
  rules::RuleStatus addRule(bool allow, const String& domain);
  rules::RuleStatus removeRule(bool allow, const String& domain);
  std::vector<String> rules(bool allow);
  // The complete list (settings export). False if it can't be read or copied.
  bool completeRules(bool allow, std::vector<String>& out);
  // Replaces a whole list (settings import): `lines` holds one domain per line. False
  // if it could not be saved (the previous list stays, in memory and on flash).
  bool replaceRules(bool allow, const std::string& lines);

  BlocklistStatus status(bool includeSettings = true);
  BlocklistHealth health();

 private:
  uint32_t runDueUpdate();  // UpdateReport::checkMs, 0 if there was nothing to check
  void logCheckTime(uint32_t ms);
  // These three: caller holds rulesLock_, not stateMutex_ (a full list takes seconds to
  // write). loadRules() is false if the file could not be read to its end; `keepPartial`
  // then still uses the part that was read (boot).
  bool loadRules(bool allow, bool keepPartial);
  bool rulesLoaded(bool allow);  // tries again if not
  bool saveRules(bool allow, const std::vector<String>& list, const rules::RuleEdit<String>& edit,
                 util::SaveMode mode);
  util::SafeFile& ruleFile(bool allow) { return allow ? allowFile_ : blockFile_; }
  void rebuildSets();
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
  int64_t buildTime_ = 0;
  uint32_t activeCrc_ = 0;
  uint32_t urlRevision_ = 0;
  update::ListSourceState source_;

  platform::LongLock updateLock_;                               // one update/upload at a time
  util::HeldLock<platform::LongLock> uploadLock_{updateLock_};  // web task: a whole upload
  uint32_t uploadCheckMs_ = 0;                                  // web task: logged by endUpload()
  platform::Mutex stateMutex_;                                  // rules + status + scheduler
  // Held across a rule change and its save (web task and boot only); always taken before
  // stateMutex_. The lists change only under both, so either is enough to read them.
  platform::LongLock rulesLock_;
  util::SafeFile blockFile_{fs_, "/custom.txt", platform::flashPacing(clock_)};  // rulesLock_
  util::SafeFile allowFile_{fs_, "/allow.txt", platform::flashPacing(clock_)};   // rulesLock_
  std::vector<String> block_, allow_;
  String url_;
  uint8_t hour_ = 2, minute_ = 0;
  int64_t lastAttempt_ = 0;
  bool lastOk_ = false;
  const char* lastCode_ = "never";         // under stateMutex_; always a static string
  std::atomic<int32_t> nextRunInMin_{-1};  // refreshed by loop() (maintenance task)
  String lastResult_ = "never";
};

}  // namespace app
