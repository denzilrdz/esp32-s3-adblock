#include "rules/rewrite_store.h"

#include <algorithm>
#include <mutex>

namespace rules {

using hal::LogLevel;
using Guard = std::lock_guard<hal::ILock>;

namespace {

constexpr const char* kTag = "rw";
constexpr const char* kLegacyTmp = "/rewrites.tmp";  // up to v0.10.0
constexpr uint32_t kRetryMs = 60000;

}  // namespace

bool RewriteStore::begin() {
  table_ = makeRewriteTable(memory_);
  if (!table_) {
    log_.log(LogLevel::kError, kTag, "out of memory for DNS rewrites");
    incomplete_ = true;
    return false;
  }
  load(true);
  return true;
}

// Into the table: all of the file or, at boot, what could be read of it. Later only if that is
// more than before.
RewriteStore::Read RewriteStore::load(bool boot) {
  util::TextBlock text(memory_);
  size_t len = 0;
  const util::SafeFile::Sink sink = [&](const char* p, size_t n) {
    len += n;
    return text.reserve(kMaxText) && text.append(p, std::min(n, kMaxText - text.size()));
  };
  util::LoadResult r = file_.load(sink);
  // Older firmware deleted the live file before renaming its temp file: a temp file alone
  // is complete, next to a live file it is an interrupted write.
  if (r == util::LoadResult::kLoaded)
    fs_.remove(kLegacyTmp);
  else if (r == util::LoadResult::kMissing && fs_.exists(kLegacyTmp) && fs_.rename(kLegacyTmp, kPath))
    r = file_.load(sink);

  // Too large: not written by any firmware, and the next edit would lose what doesn't fit.
  const bool ok = r != util::LoadResult::kFailed && len <= kMaxText;
  const bool noMemory = !ok && text.size() < std::min(len, kMaxText);
  if (!ok) {
    file_.markIncomplete();
    incomplete_ = true;
    log_.log(LogLevel::kError, kTag, noMemory ? "out of memory reading %s" : "cannot read all of %s", kPath);
  }
  const Read result = ok ? Read::kOk : noMemory ? Read::kNoMemory : Read::kDamaged;
  const size_t use = ok ? text.size() : text.size() ? util::wholeLines(text.data(), text.size()) : 0;
  if (!ok && !boot && use <= readBytes_) return result;
  readBytes_ = use;
  size_t n;
  bool all;
  {
    Guard g(lock_);
    n = table_->parse(use ? text.data() : "", use, &all);
    // After boot the clock is usually known: don't leave a gap until the next tick.
    if (!boot && clock_.wallClockSynced() && table_->activate(clock_.monotonicMs(), clock_.unixTime()))
      changes_++;
    count_ = table_->size();
  }
  if (n) log_.log(LogLevel::kInfo, kTag, "%u saved rewrite(s) loaded", static_cast<unsigned>(n));
  if (ok && all) incomplete_ = false;
  if (!ok || all) return result;
  file_.markIncomplete();
  incomplete_ = true;
  log_.log(LogLevel::kError, kTag, "damaged or excess lines in %s: some rewrites may be missing", kPath);
  return Read::kDamaged;
}

bool RewriteStore::resolve(const dns::Query& q, dns::RewriteAnswer& out) const {
  if (count_.load(std::memory_order_relaxed) == 0) return false;
  Guard g(lock_);
  return table_->resolve(q.qname, q.qnameLen, clock_.monotonicMs(), out);
}

bool RewriteStore::explain(const dns::Query& q, dns::RewriteAnswer& out, char* rule, size_t cap) const {
  if (!table_) return false;
  Guard g(lock_);
  const uint64_t now = clock_.monotonicMs();
  return table_->resolve(q.qname, q.qnameLen, now, out) &&
         table_->matchedBy(q.qname, q.qnameLen, now, rule, cap);
}

size_t RewriteStore::list(RewriteView* out, size_t max) const {
  if (!table_) return 0;
  Guard g(lock_);
  return table_->list(out, max, clock_.monotonicMs());
}

bool RewriteStore::permanentAt(const char* domain, const char* target) const {
  if (!table_) return false;
  Guard g(lock_);
  return table_->permanentAt(domain, target);
}

RewriteStatus RewriteStore::add(const char* domain, const char* target, uint32_t minutes, bool& writeFailed) {
  writeFailed = false;
  if (!table_) return RewriteStatus::kFull;
  if (!loaded()) return RewriteStatus::kNotLoaded;
  RewriteStatus st;
  {
    // resolve() waits for this lock: no logging (a blocking UART write, ~9 ms a line) or file
    // access while holding it (audit 2026-11).
    Guard g(lock_);
    st = table_->add(domain, target, minutes, clock_.monotonicMs());
    count_ = table_->size();
    if (rewriteOk(st)) changes_++;
    retryAtMs_ = 0;  // a fresh change retries a failed save at once
  }
  if (rewriteOk(st))
    log_.log(LogLevel::kInfo, kTag, minutes ? "%s -> %s for %u min" : "%s -> %s for good", domain, target,
             static_cast<unsigned>(minutes));
  writeFailed = saveChanges() == SaveResult::kFailed && rewriteOk(st);
  return st;
}

RewriteStatus RewriteStore::remove(const char* domain, const char* target, bool& writeFailed) {
  writeFailed = false;
  if (!table_) return RewriteStatus::kNotFound;
  if (!loaded()) return RewriteStatus::kNotLoaded;
  RewriteStatus st;
  {
    Guard g(lock_);
    st = table_->remove(domain, target);
    count_ = table_->size();
    if (rewriteOk(st)) changes_++;
    retryAtMs_ = 0;
  }
  writeFailed = saveChanges() == SaveResult::kFailed && rewriteOk(st);
  return st;
}

RewriteTablePtr RewriteStore::permanent(bool& noMemory) {
  noMemory = !table_;
  if (!table_) return nullptr;
  if (file_.loadIncomplete()) {
    const Read r = load(false);
    noMemory = r == Read::kNoMemory;
    if (r != Read::kOk) return nullptr;
  }
  RewriteTablePtr copy = makeRewriteTable(memory_);
  noMemory = !copy;
  if (!copy) return nullptr;
  {
    Guard g(lock_);
    *copy = *table_;
  }
  copy->keepPermanent();
  return copy;
}

bool RewriteStore::replacePermanent(const RewriteTable& next, size_t& dropped, bool& noMemory) {
  dropped = 0;
  // If the file can be read by now, its timed rewrites stay.
  if (table_ && file_.loadIncomplete()) load(false);
  const RewriteTablePtr current = makeRewriteTable(memory_);
  const RewriteTablePtr merged = current ? makeRewriteTable(memory_) : nullptr;
  noMemory = !table_ || !merged;
  if (noMemory) {
    log_.log(LogLevel::kError, kTag, "out of memory importing rewrites");
    return false;
  }
  {
    Guard g(lock_);
    *current = *table_;
  }
  // What tickTimes() starts or ends in the table until the merged one replaces it, the next
  // tickTimes() does again.
  const size_t gone = merged->merge(*current, next, clock_.monotonicMs());
  bool complete;
  uint32_t gen;
  if (!write(merged.get(), util::SaveMode::kReplace, complete, gen)) return false;
  {
    Guard g(lock_);
    *table_ = *merged;
    count_ = table_->size();
    changes_++;
    (complete ? saved_ : savedPart_) = changes_;
    retryAtMs_ = 0;
  }
  dropped = gone;
  return true;
}

RewriteStore::StartAgain RewriteStore::startAgain() {
  if (!table_) return StartAgain::kNoMemory;
  if (!file_.loadIncomplete()) return StartAgain::kNotNeeded;
  const Read r = load(false);
  if (r == Read::kOk) return StartAgain::kReadable;
  if (r == Read::kNoMemory) return StartAgain::kNoMemory;
  bool complete;
  uint32_t gen;
  if (!write(nullptr, util::SaveMode::kReplace, complete, gen)) return StartAgain::kNotSaved;
  {
    Guard g(lock_);
    (complete ? saved_ : savedPart_) = gen;
    retryAtMs_ = 0;
  }
  log_.log(LogLevel::kWarn, kTag, "%s could not be read: replaced by the %u rewrite(s) that were read", kPath,
           static_cast<unsigned>(count_.load()));
  return StartAgain::kDone;
}

void RewriteStore::tickTimes() {
  if (!table_) return;
  bool activated = false;
  size_t active = 0, dropped = 0;
  {
    Guard g(lock_);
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
}

RewriteStore::SaveResult RewriteStore::saveChanges() {
  if (!table_ || file_.loadIncomplete()) return SaveResult::kWaiting;
  {
    Guard g(lock_);
    if (changes_ == saved_) return SaveResult::kSaved;
    if (changes_ == savedPart_ && !clock_.wallClockSynced()) return SaveResult::kWaiting;
    if (retryAtMs_ && clock_.monotonicMs() < retryAtMs_) return SaveResult::kFailed;
  }
  bool complete;
  uint32_t gen;
  const bool ok = write(nullptr, util::SaveMode::kEdit, complete, gen);
  Guard g(lock_);
  retryAtMs_ = ok ? 0 : clock_.monotonicMs() + kRetryMs;
  if (!ok) return SaveResult::kFailed;
  (complete ? saved_ : savedPart_) = gen;  // a change made meanwhile is saved next time
  return complete ? SaveResult::kSaved : SaveResult::kWaiting;
}

bool RewriteStore::write(const RewriteTable* table, util::SaveMode mode, bool& complete, uint32_t& gen) {
  void* const buf = memory_.alloc ? memory_.alloc(kMaxText) : nullptr;  // not under lock_
  if (!buf) {
    log_.log(LogLevel::kError, kTag, "out of memory saving %s", kPath);
    return false;
  }
  char* const text = static_cast<char*>(buf);
  size_t n = 0;
  const bool synced = clock_.wallClockSynced();
  const int64_t unixNow = synced ? clock_.unixTime() : 0;
  if (table) {
    complete = table->serialize(text, kMaxText, n, clock_.monotonicMs(), synced, unixNow);
    gen = 0;
  } else {
    Guard g(lock_);
    complete = table_->serialize(text, kMaxText, n, clock_.monotonicMs(), synced, unixNow);
    gen = changes_;
  }
  const bool ok = file_.save(text, n, mode);
  memory_.release(buf);
  if (ok)
    incomplete_ = false;
  else
    log_.log(LogLevel::kError, kTag, "cannot save %s", kPath);
  return ok;
}

}  // namespace rules
