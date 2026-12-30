#include "app/rewrites.h"

#include <memory>
#include <new>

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

  auto f = file_.open();
  // Older firmware deleted the live file before renaming its temp file: a temp file alone
  // is complete, next to a live file it is an interrupted write.
  if (f) {
    fs_.remove(kLegacyTmp);
  } else if (fs_.exists(kLegacyTmp) && fs_.rename(kLegacyTmp, kLivePath)) {
    f = file_.open();
  }
  if (!f) return true;
  const size_t size = f->size();
  if (size > rules::RewriteTable::kMaxTextBytes) {
    log_.log(LogLevel::kWarn, kTag, "%s too large (%u bytes): ignored", kLivePath,
             static_cast<unsigned>(size));
    return true;
  }
  std::unique_ptr<char[]> buf(new (std::nothrow) char[size + 1]);
  if (!buf) return true;
  const size_t got = f->read(reinterpret_cast<uint8_t*>(buf.get()), size);
  size_t n;
  {
    platform::LockGuard g(mutex_);
    n = table_->parse(buf.get(), got);
    count_ = table_->size();
  }
  if (n) log_.log(LogLevel::kInfo, kTag, "%u saved rewrite(s) wait for the clock", static_cast<unsigned>(n));
  return true;
}

bool RewriteManager::resolve(const dns::Query& q, dns::RewriteAnswer& out) {
  if (!table_ || count_.load(std::memory_order_relaxed) == 0) return false;
  platform::LockGuard g(mutex_);
  return table_->resolve(q.qname, q.qnameLen, clock_.monotonicMs(), out);
}

rules::RewriteStatus RewriteManager::add(const String& domain, const String& target, uint32_t minutes,
                                         bool& writeFailed) {
  writeFailed = false;
  if (!table_) return rules::RewriteStatus::kFull;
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
    log_.log(LogLevel::kInfo, kTag, "%s -> %s for %u min", domain.c_str(), target.c_str(),
             static_cast<unsigned>(minutes));
  writeFailed = save() == SaveResult::kFailed && rules::rewriteOk(st);
  return st;
}

rules::RewriteStatus RewriteManager::remove(const String& domain, const String& target, bool& writeFailed) {
  writeFailed = false;
  if (!table_) return rules::RewriteStatus::kNotFound;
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
  platform::LockGuard g(mutex_);
  v.resize(table_->size());
  v.resize(table_->list(v.data(), v.size(), clock_.monotonicMs()));
  return v;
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
  save();
}

RewriteManager::SaveResult RewriteManager::save() {
  platform::LockGuard file(fileMutex_);
  std::unique_ptr<char[]> buf;
  size_t n = 0;
  uint32_t gen;
  {
    platform::LockGuard g(mutex_);
    if (changes_ == saved_) return SaveResult::kSaved;
    if (retryAtMs_ && clock_.monotonicMs() < retryAtMs_) return SaveResult::kFailed;
  }
  buf.reset(new (std::nothrow) char[rules::RewriteTable::kMaxTextBytes]);  // not under mutex_
  if (!buf) return SaveResult::kFailed;
  {
    platform::LockGuard g(mutex_);
    const uint64_t now = clock_.monotonicMs();
    const bool synced = clock_.wallClockSynced();
    if (!table_->serialize(buf.get(), rules::RewriteTable::kMaxTextBytes, n, now, synced,
                           synced ? clock_.unixTime() : 0))
      return SaveResult::kWaiting;  // expiry times unknown until the clock syncs: tick() retries
    gen = changes_;
  }
  const bool ok = file_.save(buf.get(), n);
  {
    platform::LockGuard g(mutex_);
    if (ok) {
      retryAtMs_ = 0;
      saved_ = gen;  // a change made meanwhile keeps changes_ != saved_: saved next time
    } else {
      retryAtMs_ = clock_.monotonicMs() + 60000;
    }
  }
  if (!ok) log_.log(LogLevel::kError, kTag, "cannot save %s (retrying in a minute)", kLivePath);
  return ok ? SaveResult::kSaved : SaveResult::kFailed;
}

}  // namespace app
