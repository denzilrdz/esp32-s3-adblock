#include "app/rewrites.h"

#include <cstring>

#include "platform/psram.h"

namespace app {

using hal::LogLevel;

namespace {

constexpr const char* kTag = "rw";
constexpr const char* kLivePath = "/rewrites.txt";
constexpr const char* kLegacyTmp = "/rewrites.tmp";  // up to v0.10.0

}  // namespace

bool RewriteManager::begin() {
  void* mem = platform::allocLarge(sizeof(rules::RewriteTable));
  if (!mem) {
    log_.log(LogLevel::kError, kTag, "out of memory for DNS rewrites");
    return false;
  }
  table_ = new (mem) rules::RewriteTable();

  platform::LongLockGuard file(fileLock_);
  load(true);
  return true;
}

bool RewriteManager::load(bool boot) {
  constexpr size_t kCap = rules::RewriteTable::kMaxTextBytes;
  platform::LargeBuffer buf;
  size_t len = 0;
  bool noMemory = false;
  const util::SafeFile::Sink sink = [&](const char* p, size_t n) {
    if (!buf) buf = platform::makeLargeBuffer(kCap);
    noMemory = !buf;
    if (noMemory) return false;
    if (len + n <= kCap) memcpy(buf.get() + len, p, n);
    len += n;
    return true;
  };
  util::LoadResult r = file_.load(sink);
  // Older firmware deleted the live file before renaming its temp file: a temp file alone
  // is complete, next to a live file it is an interrupted write.
  if (r == util::LoadResult::kLoaded)
    fs_.remove(kLegacyTmp);
  else if (r == util::LoadResult::kMissing && fs_.exists(kLegacyTmp) && fs_.rename(kLegacyTmp, kLivePath))
    r = file_.load(sink);

  const bool ok = r != util::LoadResult::kFailed;
  if (!ok) {
    log_.log(LogLevel::kError, kTag, noMemory ? "out of memory reading %s" : "cannot read all of %s",
             kLivePath);
    if (!boot) return false;
  }
  if (len > kCap) {  // not written by any firmware: nothing in it to keep
    log_.log(LogLevel::kWarn, kTag, "%s too large (%u bytes): ignored", kLivePath,
             static_cast<unsigned>(len));
    return ok;
  }
  const char* text = buf ? reinterpret_cast<const char*>(buf.get()) : "";
  if (!ok) len = util::wholeLines(text, buf ? len : 0);
  size_t n;
  {
    platform::LockGuard g(mutex_);
    n = table_->parse(text, len);
    // After boot the clock is usually known: don't leave a gap until the next tick().
    if (!boot && clock_.wallClockSynced() && table_->activate(clock_.monotonicMs(), clock_.unixTime()))
      changes_++;
    count_ = table_->size();
  }
  if (n) log_.log(LogLevel::kInfo, kTag, "%u saved rewrite(s) loaded", static_cast<unsigned>(n));
  return ok;
}

bool RewriteManager::loaded() {
  platform::LongLockGuard file(fileLock_);
  return !file_.loadIncomplete() || load(false);
}

bool RewriteManager::resolve(const dns::Query& q, dns::RewriteAnswer& out) {
  if (!table_ || count_.load(std::memory_order_relaxed) == 0) return false;
  platform::LockGuard g(mutex_);
  return table_->resolve(q.qname, q.qnameLen, clock_.monotonicMs(), out);
}

bool RewriteManager::explain(const dns::Query& q, dns::RewriteAnswer& out, char* rule, size_t cap) {
  if (!table_) return false;
  platform::LockGuard g(mutex_);
  const uint64_t now = clock_.monotonicMs();
  return table_->resolve(q.qname, q.qnameLen, now, out) &&
         table_->matchedBy(q.qname, q.qnameLen, now, rule, cap);
}

rules::RewriteStatus RewriteManager::add(const String& domain, const String& target, uint32_t minutes,
                                         bool& writeFailed) {
  writeFailed = false;
  if (!table_) return rules::RewriteStatus::kFull;
  if (!loaded()) return rules::RewriteStatus::kNotLoaded;
  rules::RewriteStatus st;
  {
    // resolve() takes mutex_ for every query once a rewrite exists: no logging (a
    // blocking UART write, ~9 ms a line) or file I/O while holding it (audit 2026-11).
    platform::LockGuard g(mutex_);
    st = table_->add(domain.c_str(), target.c_str(), minutes, clock_.monotonicMs());
    count_ = table_->size();
    if (rules::rewriteOk(st)) changes_++;
    retryAtMs_ = 0;  // a fresh change retries a failed save at once
  }
  if (rules::rewriteOk(st))
    log_.log(LogLevel::kInfo, kTag, minutes ? "%s -> %s for %u min" : "%s -> %s for good", domain.c_str(),
             target.c_str(), static_cast<unsigned>(minutes));
  writeFailed = save() == SaveResult::kFailed && rules::rewriteOk(st);
  return st;
}

rules::RewriteStatus RewriteManager::remove(const String& domain, const String& target, bool& writeFailed) {
  writeFailed = false;
  if (!table_) return rules::RewriteStatus::kNotFound;
  if (!loaded()) return rules::RewriteStatus::kNotLoaded;
  rules::RewriteStatus st;
  {
    platform::LockGuard g(mutex_);
    st = table_->remove(domain.c_str(), target.c_str());
    count_ = table_->size();
    if (st == rules::RewriteStatus::kRemoved) changes_++;
    retryAtMs_ = 0;
  }
  writeFailed = save() == SaveResult::kFailed && rules::rewriteOk(st);
  return st;
}

std::vector<rules::RewriteView> RewriteManager::list() {
  std::vector<rules::RewriteView> v;
  if (!table_) return v;
  v.resize(count_.load());  // not under mutex_; only this task adds entries
  platform::LockGuard g(mutex_);
  v.resize(table_->list(v.data(), v.size(), clock_.monotonicMs()));
  return v;
}

rules::RewriteTablePtr RewriteManager::permanent(bool& noMemory) {
  noMemory = false;
  if (!table_ || !loaded()) return nullptr;
  rules::RewriteTablePtr copy = rules::makeRewriteTable(platform::kLargeMemory);
  noMemory = !copy;
  if (!copy) return nullptr;
  {
    platform::LockGuard g(mutex_);
    *copy = *table_;
  }
  copy->keepPermanent();
  return copy;
}

bool RewriteManager::replacePermanent(const rules::RewriteTable& next, size_t& dropped, bool& noMemory) {
  dropped = 0;
  platform::LongLockGuard file(fileLock_);
  // If the file can be read by now, its timed rewrites stay.
  if (table_ && file_.loadIncomplete()) load(false);
  const rules::RewriteTablePtr merged = rules::makeRewriteTable(platform::kLargeMemory);
  const platform::LargeBuffer buf = platform::makeLargeBuffer(rules::RewriteTable::kMaxTextBytes);
  noMemory = !table_ || !merged || !buf;
  if (noMemory) {
    log_.log(LogLevel::kError, kTag, "out of memory importing rewrites");
    return false;
  }
  {
    platform::LockGuard g(mutex_);
    *merged = *table_;
  }
  // Only this task adds or removes entries. What tick() starts or ends in the table until the
  // copy replaces it, the next tick() does again.
  const uint64_t now = clock_.monotonicMs();
  const size_t gone = merged->replacePermanent(next, now);
  const bool synced = clock_.wallClockSynced();
  size_t n = 0;
  const bool complete =
      merged->serialize(reinterpret_cast<char*>(buf.get()), rules::RewriteTable::kMaxTextBytes, n, now,
                        synced, synced ? clock_.unixTime() : 0);
  if (!file_.save(buf.get(), n, util::SaveMode::kReplace)) {
    log_.log(LogLevel::kError, kTag, "cannot save %s", kLivePath);
    return false;
  }
  {
    platform::LockGuard g(mutex_);
    *table_ = *merged;
    count_ = table_->size();
    changes_++;
    (complete ? saved_ : savedPart_) = changes_;
    retryAtMs_ = 0;
  }
  dropped = gone;
  return true;
}

void RewriteManager::tick() {
  if (!table_) return;
  bool activated = false;
  size_t active = 0, dropped = 0;
  {
    platform::LockGuard g(mutex_);
    const uint64_t now = clock_.monotonicMs();
    table_->purgeExpired(now);  // the file keeps them until the next save: dropped at load
    if (clock_.wallClockSynced() && table_->hasPending()) {
      activated = true;
      dropped = table_->activate(now, clock_.unixTime());
      active = table_->size();
      if (dropped) changes_++;
    }
    count_ = table_->size();
  }
  if (activated)
    log_.log(LogLevel::kInfo, kTag, "clock synced: %u saved rewrite(s) active, %u expired",
             static_cast<unsigned>(active), static_cast<unsigned>(dropped));
  // The web task may be saving, at idle priority: never wait for it here. The next tick
  // saves what is still unsaved then.
  platform::TryLockGuard file(fileLock_);
  if (file) saveLocked();
}

RewriteManager::SaveResult RewriteManager::save() {
  platform::LongLockGuard file(fileLock_);
  return saveLocked();
}

RewriteManager::SaveResult RewriteManager::saveLocked() {
  platform::LargeBuffer buf;
  size_t n = 0;
  uint32_t gen;
  bool complete;
  if (file_.loadIncomplete()) return SaveResult::kWaiting;
  {
    platform::LockGuard g(mutex_);
    if (changes_ == saved_) return SaveResult::kSaved;
    if (changes_ == savedPart_ && !clock_.wallClockSynced()) return SaveResult::kWaiting;
    if (retryAtMs_ && clock_.monotonicMs() < retryAtMs_) return SaveResult::kFailed;
  }
  buf = platform::makeLargeBuffer(rules::RewriteTable::kMaxTextBytes);  // not under mutex_
  if (!buf) {
    {
      platform::LockGuard g(mutex_);
      retryAtMs_ = clock_.monotonicMs() + 60000;
    }
    log_.log(LogLevel::kError, kTag, "out of memory saving %s (retrying in a minute)", kLivePath);
    return SaveResult::kFailed;
  }
  {
    platform::LockGuard g(mutex_);
    const uint64_t now = clock_.monotonicMs();
    const bool synced = clock_.wallClockSynced();
    complete = table_->serialize(reinterpret_cast<char*>(buf.get()), rules::RewriteTable::kMaxTextBytes, n,
                                 now, synced, synced ? clock_.unixTime() : 0);
    gen = changes_;
  }
  const bool ok = file_.save(buf.get(), n);
  {
    platform::LockGuard g(mutex_);
    if (ok) {
      retryAtMs_ = 0;
      (complete ? saved_ : savedPart_) = gen;  // a change made meanwhile is saved next time
    } else {
      retryAtMs_ = clock_.monotonicMs() + 60000;
    }
  }
  if (!ok) log_.log(LogLevel::kError, kTag, "cannot save %s (retrying in a minute)", kLivePath);
  return !ok ? SaveResult::kFailed : complete ? SaveResult::kSaved : SaveResult::kWaiting;
}

}  // namespace app
