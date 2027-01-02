#include "app/blocklist_manager.h"

#include <freertos/FreeRTOS.h>
#include <freertos/task.h>

#include <memory>
#include <utility>

#include "config/backup.h"
#include "platform/psram.h"
#include "rules/rule_domain.h"

namespace app {

using hal::LogLevel;

namespace {

constexpr const char* kTag = "bl";
constexpr const char* kLivePath = "/blocklist.bin";
constexpr const char* kKeyUrl = "bl_url";
constexpr const char* kKeyHour = "bl_hour";
constexpr const char* kKeyMinute = "bl_min";
constexpr const char* kKeyResult = "bl_res";
constexpr const char* kKeyOk = "bl_ok";  // kept with bl_res: a restart showed "updated" as failed
constexpr const char* kKeyAttempt = "bl_at";
constexpr config::BlocklistUrlKeys kUrlKeys{kKeyUrl, update::BlocklistUpdater::kEtagKey};

// Published daily by .github/workflows/blocklist.yml (on GitHub Pages: release assets
// can't be replaced once the repo's releases are immutable).
#ifndef DEFAULT_BLOCKLIST_URL
#define DEFAULT_BLOCKLIST_URL "https://denzilrdz.github.io/esp32-s3-adblock/blocklist.bin"
#endif

// loop() holds the update lock for a moment on every pass, for minutes during an update.
constexpr uint32_t kUploadLockWaitMs = 1000;

void yieldBriefly() {
  vTaskDelay(1);
}

void sleepMs(uint32_t ms) {
  vTaskDelay(pdMS_TO_TICKS(ms));
}

}  // namespace

BlocklistManager::BlocklistManager(hal::IFileSystem& fs, hal::IHttpClient& http, hal::IKeyValueStore& kv,
                                   const hal::IClock& clock, hal::IRandom& random, hal::ILogger& log,
                                   blocklist::ProgressFn tick)
    : fs_(fs),
      kv_(kv),
      clock_(clock),
      log_(log),
      tick_(tick),
      limits_([] {
        blocklist::Limits l;
        l.maxEntries = blocklist::kMaxListEntries;  // ~3.9 MB; live + temp copies fit LittleFS
        return l;
      }()),
      holder_(yieldBriefly),
      matcher_(holder_),
      scheduler_(sched::ScheduleConfig{}, clock, kv, random),
      updater_(limits_, fs, http, kv, *this, log),
      source_(kv, clock),
      origin_(kv),
      rules_(fs, platform::flashPacing(clock), platform::kLargeMemory, matcher_, listsLock_, log, clock) {
  setProgress(tick);
  updater_.setWritePacing(clock, sleepMs);
}

void BlocklistManager::setProgress(blocklist::ProgressFn tick) {
  tick_ = tick;
  updater_.setProgress(tick);
}

void BlocklistManager::begin(bool withRules, bool storage) {
  storage_ = storage;
  if (!updateLock_.valid())
    log_.log(LogLevel::kError, kTag, "no memory for the update lock: no updates or uploads until a restart");
  char buf[200];
  if (config::loadBlocklistUrl(kv_, kUrlKeys, DEFAULT_BLOCKLIST_URL, buf, sizeof(buf)))
    log_.log(LogLevel::kInfo, kTag, "blocklist URL moved to the new default");
  url_ = buf;
  uint32_t v;
  if (kv_.getU32(kKeyHour, v) && v < 24) hour_ = static_cast<uint8_t>(v);
  if (kv_.getU32(kKeyMinute, v) && v < 60) minute_ = static_cast<uint8_t>(v);
  scheduler_.setTime(hour_, minute_);
  if (kv_.getString(kKeyResult, buf, sizeof(buf))) {
    lastResult_ = buf;
    update::UpdateStatus st;
    if (update::updateStatusFromResult(buf, st)) lastCode_ = update::updateStatusCode(st);
  }
  kv_.getI64(kKeyAttempt, lastAttempt_);
  uint32_t ok = 0;
  if (kv_.getU32(kKeyOk, ok)) lastOk_ = ok != 0;
  platform::LongLockGuard r(rulesLock_);
  if (!storage_) {
    // source_ and origin_ stay unread: without a list they would forget an uploaded one.
    log_.log(LogLevel::kError, kTag, "no storage: no blocklist, no updates");
    rules_.begin(withRules);  // marks the rules as not loaded, so that no edit replaces them
    return;
  }
  fs_.remove("/update.cfg");  // upstream's settings file: superseded by NVS

  const update::RecoveryResult rec = update::BlocklistUpdater::recover(fs_, limits_, update::Paths{}, tick_);
  if (rec.restoredOld) log_.log(LogLevel::kWarn, kTag, "restored previous list after an interrupted update");
  if (!rec.haveList)
    log_.log(LogLevel::kWarn, kTag, "no valid blocklist (%s): blocking only custom rules until the download",
             blocklist::formatErrorName(rec.liveError));
  origin_.begin();
  // Without a list: from the URL (also after an upload), as soon as the network is up.
  warnUnlessSaved(source_.begin(rec.haveList && install(kLivePath, rec.header)));
  rules_.begin(withRules);
}

void BlocklistManager::prepareSwap() {
  // A file-backed index (the PSRAM-short bridge) keeps the live file open; LittleFS
  // can't rename it while open, so drop it. Only custom rules block during the swap.
  if (fileBacked_) {
    publish(nullptr, false, 0, 0);
    fileBacked_ = false;
  }
}

bool BlocklistManager::install(const char* path, const blocklist::Header& h) {
  loading_.store(true);
  const bool ok = load(path, h);
  loading_.store(false);
  return ok;
}

bool BlocklistManager::load(const char* path, const blocklist::Header& h) {
  const size_t size = blocklist::fileSizeFor(h.count);
  void* mem = platform::allocLarge(size);
  if (!mem) {
    // Not enough PSRAM for old + new side by side: bridge through a file-backed index
    // so blocking never stops, free the old list, then load into memory.
    auto f = fs_.open(path, hal::FileMode::kRead);
    if (!f) return false;
    publish(std::unique_ptr<blocklist::IIndex>(new blocklist::FileIndex(std::move(f), h.count)), false,
            h.buildTime, h.crc);
    fileBacked_ = true;
    mem = platform::allocLarge(size);
    if (!mem) {
      log_.log(LogLevel::kWarn, kTag, "PSRAM exhausted: serving the list from flash");
      return true;
    }
  }
  std::shared_ptr<void> owner(mem, platform::LargeFree());
  auto f = fs_.open(path, hal::FileMode::kRead);
  uint8_t* p = static_cast<uint8_t*>(mem);
  const size_t got = f ? blocklist::readInto(*f, p, size, tick_) : 0;
  if (got != size) {
    log_.log(LogLevel::kError, kTag, "short read loading the list (%u of %u bytes)",
             static_cast<unsigned>(got), static_cast<unsigned>(size));
    return fileBacked_;  // keep whatever is live
  }
  publish(std::unique_ptr<blocklist::IIndex>(
              new blocklist::MemoryIndex(p + blocklist::kHeaderSize, h.count, std::move(owner))),
          true, h.buildTime, h.crc);
  fileBacked_ = false;
  log_.log(LogLevel::kInfo, kTag, "loaded %u domains into PSRAM (%u KB)", static_cast<unsigned>(h.count),
           static_cast<unsigned>(size / 1024));
  return true;
}

void BlocklistManager::publish(std::unique_ptr<blocklist::IIndex> index, bool inMemory, int64_t buildTime,
                               uint32_t crc) {
  // DNS readers still use the lock-free holder. Dashboard readers see the count,
  // storage mode and 64-bit build time from the same publication.
  platform::LockGuard g(stateMutex_);
  holder_.publish(std::move(index));
  inMemory_ = inMemory;
  buildTime_ = buildTime;
  activeCrc_ = crc;
  source_.setLiveCrc(crc);
  origin_.setLiveCrc(crc);
}

bool BlocklistManager::hasActiveList() {
  platform::LockGuard g(stateMutex_);
  return holder_.count() != 0;
}

bool BlocklistManager::matchesActiveList(uint32_t crc) {
  platform::LockGuard g(stateMutex_);
  return holder_.count() != 0 && activeCrc_ == crc;
}

void BlocklistManager::record(const update::UpdateReport& r) {
  lastAttempt_ = clock_.wallClockSynced() ? clock_.unixTime() : 0;
  lastOk_ = r.success();
  lastCode_ = update::updateStatusCode(r.status);
  lastResult_ =
      String(update::updateStatusName(r.status)) + (r.detail[0] ? String(": ") + r.detail : String());
  kv_.setString(kKeyResult, lastResult_.c_str());
  kv_.setI64(kKeyAttempt, lastAttempt_);
  kv_.setU32(kKeyOk, lastOk_ ? 1 : 0);
}

void BlocklistManager::loop() {
  logCheckTime(runDueUpdate());  // after the update lock is released
}

void BlocklistManager::logCheckTime(uint32_t ms) {
  if (ms) log_.log(LogLevel::kInfo, kTag, "checking and loading took %u ms", static_cast<unsigned>(ms));
}

uint32_t BlocklistManager::runDueUpdate() {
  if (!storage_) return 0;
  // Never wait behind a potentially slow dashboard upload on the watched task.
  platform::TryLockGuard updating(updateLock_);
  if (!updating) return 0;
  String url;
  uint32_t revision, ticket;
  {
    platform::LockGuard g(stateMutex_);
    if (source_.uploaded()) return 0;
    if (source_.requested()) scheduler_.requestNow();
    const bool due = scheduler_.due();
    nextRunInMin_.store(scheduler_.minutesUntilNext());
    if (!due) return 0;
    url = url_;
    revision = urlRevision_;
    ticket = source_.downloadStarted();
  }
  log_.log(LogLevel::kInfo, kTag, "updating blocklist from %s", url.c_str());
  const update::UpdateReport r = updater_.update(url.c_str());
  bool saved;
  {
    platform::LockGuard g(stateMutex_);
    record(r);
    // `url`, not url_: that one may have changed meanwhile.
    const bool originSaved = !r.success() || origin_.downloaded(url.c_str());
    // setUrl() can run during the download. Never retain the previous URL's
    // ETag or mark the new URL as already updated today (it has requested its own run).
    if (revision != urlRevision_) {
      kv_.erase(update::BlocklistUpdater::kEtagKey);
    } else if (r.success()) {
      scheduler_.markSuccess();
    } else {
      scheduler_.markFailure();
    }
    // Last: a restart before this downloads again.
    saved = source_.downloadFinished(ticket, r.success()) && originSaved;
    nextRunInMin_.store(scheduler_.minutesUntilNext());
  }
  warnUnlessSaved(saved);
  return r.checkMs;
}

bool BlocklistManager::beginUpload() {
  if (!storage_ || !uploadLock_.acquire(kUploadLockWaitMs)) return false;
  updater_.reclaimSpace();
  // That can replace a damaged uploaded list with its backup, or leave none, and this
  // upload may never arrive.
  bool saved;
  {
    platform::LockGuard g(stateMutex_);
    saved = source_.liveListChecked();
  }
  warnUnlessSaved(saved);
  return true;
}

void BlocklistManager::endUpload() {
  if (!uploadLock_.held()) return;
  if (holder_.count() == 0) {
    requestUpdate();  // blocking must not stay off
  } else {
    // A failed install may have gone back to the backup, which can be another list.
    bool saved;
    {
      platform::LockGuard g(stateMutex_);
      saved = source_.liveListChecked();
    }
    warnUnlessSaved(saved);
  }
  uploadLock_.release();
  logCheckTime(uploadCheckMs_);
  uploadCheckMs_ = 0;
}

update::UpdateReport BlocklistManager::installUpload(const char* path, bool& sourceSaved) {
  sourceSaved = true;
  uint32_t ticket;
  {
    platform::LockGuard g(stateMutex_);
    ticket = source_.ticket();  // the file has arrived; updates are locked out since beginUpload()
  }
  const update::UpdateReport r = updater_.installFile(path);
  uploadCheckMs_ = r.checkMs;
  if (!r.success()) return r;  // only the uploader is told: schedule and last result stay
  {
    platform::LockGuard g(stateMutex_);
    sourceSaved = source_.uploadInstalled(ticket);
    origin_.uploaded();  // if that can't be saved, status() still says ""
    record(r);
  }
  warnUnlessSaved(sourceSaved);
  return r;
}

void BlocklistManager::requestUpdate() {
  bool saved;
  {
    platform::LockGuard g(stateMutex_);
    saved = source_.requestUpdate();
  }
  warnUnlessSaved(saved);
}

void BlocklistManager::warnUnlessSaved(bool saved) {
  if (!saved)
    log_.log(LogLevel::kWarn, kTag, "could not save where the list comes from: a restart may forget it");
}

const char* BlocklistManager::defaultUrl() {
  return DEFAULT_BLOCKLIST_URL;
}

BlocklistManager::SetUrl BlocklistManager::setUrl(const String& url) {
  // Same rules as a settings import: an unchecked long URL worked until the next boot
  // (begin() reads it into 200 bytes) and made exports that imports refuse.
  if (!config::validBlocklistUrl(url.c_str(), url.length(), nullptr)) return SetUrl::kInvalid;
  bool saved = true;
  {
    platform::LockGuard g(stateMutex_);
    if (!storage_ && url_ != config::blocklistUrlInEffect(url.c_str(), url.length(), DEFAULT_BLOCKLIST_URL))
      return SetUrl::kNoStorage;
    const char* next = config::saveBlocklistUrl(kv_, kUrlKeys, DEFAULT_BLOCKLIST_URL, url.c_str(),
                                                url.length(), url_.c_str());
    if (!next) return SetUrl::kNotSaved;
    if (url_ != next) {
      url_ = next;
      ++urlRevision_;
      saved = source_.requestUpdate();  // after the URL: a restart in between keeps an uploaded list
    }
  }
  warnUnlessSaved(saved);
  return SetUrl::kSaved;
}

bool BlocklistManager::setTime(uint8_t hour, uint8_t minute) {
  if (hour > 23 || minute > 59) return false;
  platform::LockGuard g(stateMutex_);
  if (!config::saveBlocklistTime(kv_, kKeyHour, kKeyMinute, hour, minute, hour_)) return false;
  hour_ = hour;
  minute_ = minute;
  scheduler_.setTime(hour, minute);
  return true;
}

bool BlocklistManager::normalise(const String& in, String& out) {
  char buf[rules::kMaxRuleDomain + 1];
  if (!rules::normaliseRule(in.c_str(), in.length(), buf, sizeof(buf))) return false;
  out = buf;
  return true;
}

rules::RuleStatus BlocklistManager::addRule(bool allow, const String& domain) {
  String d;
  if (!normalise(domain, d)) return rules::RuleStatus::kInvalidDomain;
  platform::LongLockGuard r(rulesLock_);
  return rules_.add(allow, {d.c_str(), d.length()});
}

rules::RuleStatus BlocklistManager::removeRule(bool allow, const String& domain) {
  String d;
  if (!normalise(domain, d)) return rules::RuleStatus::kNotFound;
  platform::LongLockGuard r(rulesLock_);
  return rules_.remove(allow, {d.c_str(), d.length()});
}

bool BlocklistManager::lastingRule(bool allow, const String& domain) const {
  String d;
  return normalise(domain, d) && rules(allow)->contains({d.c_str(), d.length()});
}

rules::RuleStatus BlocklistManager::addTimedAllow(const String& domain, uint32_t seconds, bool& thisRunOnly) {
  thisRunOnly = false;
  String d;
  if (!normalise(domain, d) || d.indexOf('*') >= 0) return rules::RuleStatus::kInvalidDomain;  // no pattern
  platform::LongLockGuard r(rulesLock_);
  return rules_.addTimed({d.c_str(), d.length()}, seconds, thisRunOnly);
}

void BlocklistManager::saveTimedAllows() {
  // The web task may be saving rules, at idle priority: never wait for it here.
  platform::TryLockGuard r(rulesLock_);
  if (r) rules_.saveTimedChanges();
}

rules::RuleStatus BlocklistManager::replaceRules(bool allow, const rules::RuleListPtr& next) {
  platform::LongLockGuard r(rulesLock_);
  return rules_.replace(allow, next);
}

void BlocklistManager::replaceRules(const rules::RuleListPtr& block, const rules::RuleListPtr& allow,
                                    rules::RuleStatus& blockStatus, rules::RuleStatus& allowStatus) {
  platform::LongLockGuard r(rulesLock_);
  rules_.replaceBoth(block, allow, blockStatus, allowStatus);
}

rules::RuleStatus BlocklistManager::reloadRules(bool giveUp, bool& gaveUp) {
  platform::LongLockGuard r(rulesLock_);
  gaveUp = false;
  return rules_.reload(giveUp ? &gaveUp : nullptr);
}

rules::RuleListPtr BlocklistManager::completeRules(bool allow, rules::RuleStatus& why) {
  platform::LongLockGuard r(rulesLock_);
  return rules_.complete(allow, &why);
}

BlocklistHealth BlocklistManager::health() {
  BlocklistHealth h;
  platform::LockGuard g(stateMutex_);
  h.loading = loading_.load();  // under the lock, so that it fits inMemory_
  h.entries = holder_.count();
  h.inMemory = inMemory_;
  h.timeSynced = scheduler_.timeValid();
  h.lastSuccessDate = scheduler_.lastSuccessDate();
  h.buildTime = buildTime_;
  h.lastAttempt = lastAttempt_;
  h.lastOk = lastOk_;
  h.lastResult = lastCode_;
  h.uploaded = source_.uploaded();
  h.leftUploadAt = source_.leftUploadAt();
  h.nextRunInMin = h.uploaded ? -1 : nextRunInMin_.load();
  return h;
}

BlocklistStatus BlocklistManager::status(bool includeSettings) {
  BlocklistStatus s;
  platform::LockGuard g(stateMutex_);
  s.entries = holder_.count();
  s.inMemory = inMemory_;
  s.timeSynced = scheduler_.timeValid();
  s.lastSuccessDate = scheduler_.lastSuccessDate();
  s.buildTime = buildTime_;
  s.lastAttempt = lastAttempt_;
  s.lastOk = lastOk_;
  s.lastResult = lastResult_;
  s.hour = hour_;
  s.minute = minute_;
  s.source = source_.source();
  s.downloading = storage_ && updateLock_.valid() && source_.downloading();  // else none ever runs
  if (!source_.uploaded()) s.from = origin_.url();
  if (includeSettings) s.url = url_;
  return s;
}

}  // namespace app
