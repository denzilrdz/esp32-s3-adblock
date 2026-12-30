#include "rules/rule_store.h"

#include <algorithm>
#include <cstring>
#include <mutex>
#include <new>
#include <utility>

namespace rules {

namespace {

constexpr const char* kTag = "rules";
constexpr uint8_t kSkipped = 1, kBlockIncomplete = 2, kAllowIncomplete = 4, kTimedIncomplete = 8;

const char* listName(bool allow) {
  return allow ? "allow" : "block";
}

}  // namespace

RuleStore::RuleStore(hal::IFileSystem& fs, util::Pacing pacing, util::Memory memory,
                     blocklist::Matcher& matcher, hal::ILock& listsLock, hal::ILogger& log,
                     const hal::IClock& clock)
    : memory_(memory),
      matcher_(matcher),
      listsLock_(listsLock),
      log_(log),
      clock_(clock),
      blockFile_(fs, "/custom.txt", pacing),
      allowFile_(fs, "/allow.txt", pacing),
      timedFile_(fs, "/allow_until.txt", pacing),
      block_(std::make_shared<RuleList>(memory)),
      allow_(block_) {}

RuleStore::~RuleStore() {
  if (timed_) memory_.release(timed_);
}

void RuleStore::begin(bool load) {
  if (load) {
    RuleListPtr block, allow;
    TimedText timed;
    read(false, block);
    read(true, allow);
    readTimed(timed);
    const bool ok = install(std::move(block), std::move(allow), &timed);
    release(timed);
    if (ok) {
      noteProblems();
      return;
    }
  }
  blockFile_.skipLoad();
  allowFile_.skipLoad();
  timedFile_.skipLoad();
  skipped_ = blockFile_.loadIncomplete() || allowFile_.loadIncomplete() || timedFile_.loadIncomplete();
  if (skipped_)
    log_.log(hal::LogLevel::kError, kTag, "custom rules not loaded: %s",
             load ? "out of memory" : "the last start hung or crashed");
  noteProblems();
}

RuleStatus RuleStore::read(bool allow, RuleListPtr& next) {
  auto list = std::make_shared<RuleList>(memory_);
  RuleReader reader(*list, kMaxRules);
  bool noMemory = false;
  const bool ok = file(allow).load([&](const char* p, size_t n) {
    noMemory = !reader.add(p, n);
    return !noMemory;
  }) != util::LoadResult::kFailed;
  if (ok) noMemory = !reader.finish();
  if (noMemory) file(allow).markIncomplete();
  list->trim();
  next = std::move(list);
  if (ok && !noMemory) return RuleStatus::kOk;
  log_.log(hal::LogLevel::kError, kTag, "%s all %s rules (got %u)",
           noMemory ? "out of memory reading" : "cannot read", listName(allow),
           static_cast<unsigned>(next->count()));
  return noMemory ? RuleStatus::kNoMemory : RuleStatus::kNotLoaded;
}

RuleStatus RuleStore::reload() {
  if (!skipped_) {
    const RuleStatus block = retry(false), allow = retry(true), timed = retryTimed();
    if (stale_) {
      std::lock_guard<hal::ILock> g(listsLock_);
      republish();
    }
    if (block != RuleStatus::kOk) return block;
    if (allow != RuleStatus::kOk) return allow;
    return timed == RuleStatus::kOk && stale_ ? RuleStatus::kNoMemory : timed;
  }
  RuleListPtr block, allow;
  TimedText timed;
  const RuleStatus b = read(false, block);
  const RuleStatus a = b == RuleStatus::kNoMemory ? b : read(true, allow);
  const RuleStatus t = a == RuleStatus::kNoMemory ? a : readTimed(timed);
  const bool ok = t != RuleStatus::kNoMemory && install(std::move(block), std::move(allow), &timed);
  release(timed);
  if (!ok) {
    log_.log(hal::LogLevel::kError, kTag, "out of memory: the custom rules stay off");
    return RuleStatus::kNoMemory;
  }
  skipped_ = false;
  noteProblems();
  log_.log(hal::LogLevel::kInfo, kTag, "custom rules loaded: %u block, %u allow",
           static_cast<unsigned>(block_->count()), static_cast<unsigned>(allow_->count()));
  return b != RuleStatus::kOk ? b : a != RuleStatus::kOk ? a : t;
}

RuleStatus RuleStore::retry(bool allow) {
  if (!file(allow).loadIncomplete()) return RuleStatus::kOk;
  RuleListPtr next;
  RuleStatus st = read(allow, next);
  if (st != RuleStatus::kOk) return st;  // keep the part from the start
  if (!install(allow ? block_ : next, allow ? next : allow_, nullptr)) {
    file(allow).markIncomplete();
    return RuleStatus::kNoMemory;
  }
  noteProblems();
  return RuleStatus::kOk;
}

// Before an edit or export of one list.
RuleStatus RuleStore::ready(bool allow) {
  if (!skipped_) return retry(allow);
  if (reload() == RuleStatus::kNoMemory) return RuleStatus::kNoMemory;
  return file(allow).loadIncomplete() ? RuleStatus::kNotLoaded : RuleStatus::kOk;
}

RuleStatus RuleStore::add(bool allow, Rule r) {
  RuleStatus st = ready(allow);
  if (st != RuleStatus::kOk) return st;
  RuleListPtr next;
  st = withRule(allow ? *allow_ : *block_, r, kMaxRules, next);
  return next ? save(allow, next, util::SaveMode::kEdit) : st;
}

RuleStatus RuleStore::remove(bool allow, Rule r) {
  RuleStatus st;
  if (allow) {
    if (skipped_ && reload() == RuleStatus::kNoMemory) return RuleStatus::kNoMemory;
    if (removeTimed(r, st)) return st;
  }
  st = ready(allow);
  if (st != RuleStatus::kOk) return st;
  RuleListPtr next;
  st = withoutRule(allow ? *allow_ : *block_, r, next);
  // Not found, but it may be in the part of the other file that could not be read.
  if (allow && st == RuleStatus::kNotFound && timedFile_.loadIncomplete()) return RuleStatus::kTimedNotLoaded;
  return next ? save(allow, next, util::SaveMode::kEdit) : st;
}

RuleStatus RuleStore::replace(bool allow, const RuleListPtr& next) {
  // For the other list. A damaged file doesn't matter here: this may be its replacement.
  if (skipped_ && reload() == RuleStatus::kNoMemory) return RuleStatus::kNoMemory;
  return save(allow, next, util::SaveMode::kReplace);
}

RuleStatus RuleStore::save(bool allow, const RuleListPtr& next, util::SaveMode mode) {
  RuleListPtr block = allow ? block_ : next, other = allow ? next : allow_;
  Sets sets;
  bool built;
  {
    std::lock_guard<hal::ILock> g(listsLock_);
    built = buildSets(*block, *other, nullptr, sets);
  }
  if (!built) {
    log_.log(hal::LogLevel::kError, kTag, "out of memory changing the %s rules", listName(allow));
    return RuleStatus::kNoMemory;
  }
  if (!file(allow).save(next->text(), next->bytes(), mode)) {
    log_.log(hal::LogLevel::kError, kTag, "cannot write the %s rules to flash", listName(allow));
    return RuleStatus::kNotSaved;
  }
  apply(std::move(block), std::move(other), std::move(sets), nullptr);
  noteProblems();
  if (allow) saveTimedChanges();  // a permanent rule may have taken over
  return RuleStatus::kOk;
}

// ---- what lookups use ----

bool RuleStore::buildSets(const RuleList& block, const RuleList& allow, const TimedAllowTable::Edit* edit,
                          Sets& out) const {
  const size_t timed = (timed_ ? timed_->size() : 0) + (edit && edit->adds ? 1 : 0);
  out.block = blocklist::DomainSet(memory_);
  out.allow = blocklist::DomainSet(memory_);
  out.timedRevision = timedRevision_;
  if (!out.block.reserve(block.count()) || !out.allow.reserve(allow.count() + timed)) return false;
  for (const Rule r : block) out.block.add(r.text, r.len);
  for (const Rule r : allow) out.allow.add(r.text, r.len);
  if (timed_)
    timed_->forEachActive([&](const char* d, size_t len) {
      if (edit && edit->entry.len == len && memcmp(edit->entry.domain, d, len) == 0) return;
      out.allow.add(d, len);
    });
  if (edit && edit->adds) out.allow.add(edit->entry.domain, edit->entry.len);
  out.block.finalize();
  out.allow.finalize();
  return out.block.ok() && out.allow.ok();
}

void RuleStore::publish(Sets& sets) {
  matcher_.setCustom(std::move(sets.block), std::move(sets.allow));
  setsRevision_++;
  stale_ = false;
}

void RuleStore::republish() {
  Sets sets;
  if (buildSets(*block_, *allow_, nullptr, sets)) {
    publish(sets);
  } else {
    stale_ = true;
  }
}

bool RuleStore::install(RuleListPtr block, RuleListPtr allow, const TimedText* timed) {
  std::lock_guard<hal::ILock> g(listsLock_);  // `block` and `allow` are freed after it
  Sets sets;
  if (timed && timed_) {
    timed_->parse(timed->data, timed->len);
    tickLocked(readAllowClock(clock_));  // the clock is known after most restarts
  }
  if (!buildSets(*block, *allow, nullptr, sets)) {
    if (timed && timed_) timed_->parse(nullptr, 0);
    return false;
  }
  block_.swap(block);
  allow_.swap(allow);
  dropReplaced();
  publish(sets);
  return true;
}

void RuleStore::apply(RuleListPtr block, RuleListPtr allow, Sets sets, const TimedAllowTable::Edit* edit) {
  TimedAllowTable::Tick t;
  {
    std::lock_guard<hal::ILock> g(listsLock_);
    block_.swap(block);  // the old lists are freed after the lock
    allow_.swap(allow);
    // What ended during the save must not come back with sets from before it.
    // One reading of the clock: what table and sets take for over must be the same.
    const AllowClock now = readAllowClock(clock_);
    t = tickLocked(now);
    if (edit) timed_->apply(*edit, now.nowMs);
    dropReplaced();
    if (sets.timedRevision == timedRevision_) {
      publish(sets);
    } else {
      republish();
    }
  }
  logTick(t);
}

// ---- allow rules with an end ----

bool RuleStore::makeTable() {
  if (timed_) return true;
  void* p = memory_.alloc ? memory_.alloc(sizeof(TimedAllowTable)) : nullptr;
  if (!p) return false;
  auto* table = new (p) TimedAllowTable();
  std::lock_guard<hal::ILock> g(listsLock_);
  timed_ = table;
  return true;
}

void RuleStore::release(TimedText& text) {
  if (text.data) memory_.release(text.data);
  text = {};
}

// `text`: whole lines, also after an error (kTimedNotLoaded). The caller releases it.
RuleStatus RuleStore::readTimed(TimedText& text) {
  constexpr size_t kCap = TimedAllowTable::kMaxTextBytes;
  bool noMemory = false;
  const bool ok = timedFile_.load([&](const char* p, size_t n) {
    if (!text.data) text.data = memory_.alloc ? static_cast<char*>(memory_.alloc(kCap)) : nullptr;
    noMemory = !text.data;
    if (noMemory) return false;
    n = std::min(n, kCap - text.len);  // no firmware writes more
    memcpy(text.data + text.len, p, n);
    text.len += n;
    return true;
  }) != util::LoadResult::kFailed;
  if (!ok) text.len = util::wholeLines(text.data, text.len);
  if (text.len && !makeTable()) noMemory = true;
  if (noMemory) {
    text.len = 0;
    timedFile_.markIncomplete();
  }
  if (ok && !noMemory) return RuleStatus::kOk;
  log_.log(hal::LogLevel::kError, kTag, "%s all timed allow rules",
           noMemory ? "out of memory reading" : "cannot read");
  return noMemory ? RuleStatus::kNoMemory : RuleStatus::kTimedNotLoaded;
}

RuleStatus RuleStore::retryTimed() {
  if (!timedFile_.loadIncomplete()) return RuleStatus::kOk;
  TimedText text;
  const RuleStatus st = readTimed(text);
  if (st == RuleStatus::kOk) {
    std::lock_guard<hal::ILock> g(listsLock_);
    if (timed_) timed_->parse(text.data, text.len);  // instead of the part from the start
    tickLocked(readAllowClock(clock_));
    dropReplaced();
    republish();
  }
  release(text);
  noteProblems();
  return st;
}

RuleStatus RuleStore::addTimed(Rule r, uint32_t seconds, bool& thisRunOnly) {
  thisRunOnly = false;
  if (skipped_ && reload() == RuleStatus::kNoMemory) return RuleStatus::kNoMemory;
  if (allow_->contains(r)) return RuleStatus::kOk;
  const RuleStatus st = retryTimed();
  if (st != RuleStatus::kOk) return st;
  if (!makeTable()) return RuleStatus::kNoMemory;
  const AllowClock now = readAllowClock(clock_);
  thisRunOnly = !now.synced;
  TimedAllowTable::Edit edit;
  {
    std::lock_guard<hal::ILock> g(listsLock_);
    edit = timed_->planAdd(r.text, r.len, seconds, now);
  }
  return commitTimed(edit);
}

bool RuleStore::removeTimed(Rule r, RuleStatus& result) {
  const RuleStatus loaded = retryTimed();
  if (!timed_) return false;
  TimedAllowTable::Edit edit;
  {
    std::lock_guard<hal::ILock> g(listsLock_);
    edit = timed_->planRemove(r.text, r.len);
  }
  if (edit.status == RuleStatus::kNotFound) return false;
  result = loaded == RuleStatus::kOk ? commitTimed(edit) : loaded;
  return true;
}

RuleStatus RuleStore::commitTimed(const TimedAllowTable::Edit& edit) {
  if (edit.status != RuleStatus::kOk) return edit.status;
  Sets sets;
  bool built;
  {
    std::lock_guard<hal::ILock> g(listsLock_);
    built = buildSets(*block_, *allow_, &edit, sets);
  }
  if (!built) return RuleStatus::kNoMemory;
  const RuleStatus st = edit.save ? writeTimed(&edit) : RuleStatus::kOk;
  if (st == RuleStatus::kOk) apply(block_, allow_, std::move(sets), &edit);
  return st;
}

RuleStatus RuleStore::writeTimed(const TimedAllowTable::Edit* edit) {
  constexpr size_t kCap = TimedAllowTable::kMaxTextBytes;
  TimedText text;
  text.data = memory_.alloc ? static_cast<char*>(memory_.alloc(kCap)) : nullptr;
  if (!text.data) return RuleStatus::kNoMemory;
  uint32_t changes;
  {
    std::lock_guard<hal::ILock> g(listsLock_);
    text.len = timed_->serialize(edit, clock_.monotonicMs(), text.data, kCap);
    changes = timed_->changes();
  }
  const bool ok = timedFile_.save(text.data, text.len);
  release(text);
  if (!ok) {
    log_.log(hal::LogLevel::kError, kTag, "cannot write the timed allow rules to flash");
    return RuleStatus::kNotSaved;
  }
  std::lock_guard<hal::ILock> g(listsLock_);
  timed_->markSaved(changes);
  return RuleStatus::kOk;
}

void RuleStore::saveTimedChanges() {
  if (!timed_ || skipped_ || timedFile_.loadIncomplete() || clock_.monotonicMs() < timedRetryAtMs_) return;
  {
    std::lock_guard<hal::ILock> g(listsLock_);
    if (!timed_->unsaved()) return;
  }
  timedRetryAtMs_ = writeTimed(nullptr) == RuleStatus::kOk ? 0 : clock_.monotonicMs() + 60000;
}

TimedAllowTable::Tick RuleStore::tickLocked(const AllowClock& now) {
  TimedAllowTable::Tick t;
  if (timed_) t = timed_->tick(now);
  if (t.changed()) timedRevision_++;
  return t;
}

void RuleStore::dropReplaced() {
  if (!timed_ || timed_->size() == 0) return;
  for (const Rule r : *allow_) timed_->takeOver(r.text, r.len);
}

void RuleStore::tickTimed() {
  TimedAllowTable::Tick t;
  bool stale;
  {
    std::lock_guard<hal::ILock> g(listsLock_);
    t = tickLocked(readAllowClock(clock_));
    if (t.changed() || stale_) republish();
    stale = stale_;
  }
  if (stale != staleLogged_) {
    staleLogged_ = stale;
    log_.log(stale ? hal::LogLevel::kError : hal::LogLevel::kInfo, kTag,
             stale ? "out of memory: custom rules apply as before the last change, trying again"
                   : "custom rules are up to date again");
  }
  logTick(t);
}

void RuleStore::logTick(const TimedAllowTable::Tick& t) {
  if (t.changed() || t.dropped)
    log_.log(hal::LogLevel::kInfo, kTag, "timed allow rules: %u started, %u ended", t.started,
             static_cast<unsigned>(t.ended) + t.dropped);
}

bool RuleStore::timedAllows(util::Block<TimedAllowView>& out) const {
  if (!timed_) return true;
  if (!out.reserve(TimedAllowTable::kMax)) return false;  // before the lock
  const TimedAllowView none;
  while (out.size() < TimedAllowTable::kMax) out.push(none);
  std::lock_guard<hal::ILock> g(listsLock_);
  out.truncate(timed_->list(out.data(), TimedAllowTable::kMax, clock_.monotonicMs()));
  return true;
}

diag::WhyMatch RuleStore::explain(const char* name, size_t len, blocklist::MatchTrace& trace) const {
  // match() can read flash, so not under the lock. The rule that matched is still in the
  // list if no new sets were published meanwhile; else look again.
  const blocklist::MatchTrace asked = trace;
  diag::WhyMatch m;
  for (int tries = 0; tries < 3; tries++) {
    uint32_t revision;
    {
      std::lock_guard<hal::ILock> g(listsLock_);
      revision = setsRevision_;
    }
    trace = asked;
    m = diag::WhyMatch{};
    m.result = matcher_.match(name, len, &trace);
    const bool allow = trace.source == blocklist::MatchSource::kCustomAllow;
    if (!allow && trace.source != blocklist::MatchSource::kCustomBlock) return m;
    const Rule r{name + trace.offset, len - trace.offset};
    std::lock_guard<hal::ILock> g(listsLock_);
    m.timed = allow && timed_ && timed_->active(r.text, r.len, clock_.monotonicMs(), m.secondsLeft);
    m.removed = stale_ && !m.timed && !(allow ? allow_ : block_)->contains(r);
    if (setsRevision_ == revision) break;
  }
  return m;
}

RuleListPtr RuleStore::list(bool allow) const {
  std::lock_guard<hal::ILock> g(listsLock_);
  return allow ? allow_ : block_;
}

RuleListPtr RuleStore::complete(bool allow) {
  return ready(allow) == RuleStatus::kOk ? list(allow) : nullptr;
}

void RuleStore::noteProblems() {
  uint8_t p = 0;
  if (skipped_) {
    p = kSkipped;
  } else {
    if (blockFile_.loadIncomplete()) p |= kBlockIncomplete;
    if (allowFile_.loadIncomplete()) p |= kAllowIncomplete;
    if (timedFile_.loadIncomplete()) p |= kTimedIncomplete;
  }
  problems_.store(p);
}

RuleProblems RuleStore::problems() const {
  const uint8_t p = problems_.load();
  RuleProblems out;
  out.skipped = (p & kSkipped) != 0;
  out.blockIncomplete = (p & kBlockIncomplete) != 0;
  out.allowIncomplete = (p & kAllowIncomplete) != 0;
  out.timedIncomplete = (p & kTimedIncomplete) != 0;
  out.stale = stale_;
  return out;
}

}  // namespace rules
