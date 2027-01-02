#include "rules/rule_store.h"

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <new>
#include <utility>

#include "blocklist/hash.h"

namespace rules {

namespace {

constexpr const char* kTag = "rules";
constexpr uint8_t kSkipped = 1, kBlockIncomplete = 2, kAllowIncomplete = 4, kTimedIncomplete = 8;

const char* listName(bool allow) {
  return allow ? "allow" : "block";
}

}  // namespace

void warnGoesOver(const RuleProblems& before, const RuleProblems& now, const RuleList& blocks,
                  const char* domain, char* out, size_t cap) {
  out[0] = 0;
  char name[kMaxRuleDomain + 1];
  Rule own;
  if (!normaliseRule(domain, strlen(domain), name, sizeof(name))) return;
  if (before.skipped && goesOver(blocks, name, own))
    snprintf(out, cap, "your own block rule %.*s was off after a failed start, and this goes over it",
             static_cast<int>(own.len), own.text);
  else if (now.blockIncomplete)
    snprintf(out, cap, "some of your own block rules can't be read, and this may go over one of them");
}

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

RuleStatus RuleStore::reload(bool* gaveUp) {
  if (gaveUp) *gaveUp = false;
  if (!skipped_) {
    const RuleStatus block = retry(false), allow = retry(true);
    RuleStatus timed = retryTimed();
    if (timed == RuleStatus::kTimedNotLoaded && gaveUp) {
      timed = writeTimed(nullptr, util::SaveMode::kReplace);
      if (timed == RuleStatus::kOk) {
        *gaveUp = true;
        noteProblems();
        log_.log(hal::LogLevel::kWarn, kTag, "timed allow rules that could not be read are removed");
      }
    }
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

void RuleStore::replaceBoth(const RuleListPtr& block, const RuleListPtr& allow, RuleStatus& blockStatus,
                            RuleStatus& allowStatus) {
  blockStatus = allowStatus = RuleStatus::kNoMemory;
  const bool wasSkipped = skipped_;
  TimedText timed;
  Sets sets, half;  // half: if the allow rules can't be saved
  if ((wasSkipped && readTimed(timed) == RuleStatus::kNoMemory) || !reserve(*block, *allow, sets) ||
      (!wasSkipped && !reserve(*block, *allow_, half))) {
    release(timed);
    noMemory("importing the rules");
    return;
  }
  blockStatus = write(false, *block, util::SaveMode::kReplace);
  allowStatus =
      blockStatus == RuleStatus::kOk ? write(true, *allow, util::SaveMode::kReplace) : RuleStatus::kNotSaved;
  if (allowStatus == RuleStatus::kOk) {
    take(block, allow, wasSkipped ? &timed : nullptr, nullptr, std::move(sets));
    skipped_ = false;
  } else if (blockStatus == RuleStatus::kOk && !wasSkipped) {
    take(block, allow_, nullptr, nullptr, std::move(half));
  }
  release(timed);
  if (skipped_) {
    sets = Sets{};
    reload();  // what is on flash now
  }
  noteProblems();
  saveTimedChanges();
}

RuleStatus RuleStore::save(bool allow, const RuleListPtr& next, util::SaveMode mode) {
  RuleListPtr block = allow ? block_ : next, other = allow ? next : allow_;
  Sets sets;
  if (!reserve(*block, *other, sets)) return noMemory("changing the rules");
  const RuleStatus st = write(allow, *next, mode);
  if (st != RuleStatus::kOk) return st;
  take(std::move(block), std::move(other), nullptr, nullptr, std::move(sets));
  noteProblems();
  if (allow) saveTimedChanges();  // a permanent rule may have taken over
  return RuleStatus::kOk;
}

RuleStatus RuleStore::write(bool allow, const RuleList& next, util::SaveMode mode) {
  if (file(allow).save(next.text(), next.bytes(), mode)) return RuleStatus::kOk;
  log_.log(hal::LogLevel::kError, kTag, "cannot write the %s rules to flash", listName(allow));
  return RuleStatus::kNotSaved;
}

RuleStatus RuleStore::noMemory(const char* doing) {
  log_.log(hal::LogLevel::kError, kTag, "out of memory %s", doing);
  return RuleStatus::kNoMemory;
}

// ---- what lookups use ----

bool RuleStore::reserve(const RuleList& block, const RuleList& allow, Sets& out) const {
  out.block = blocklist::DomainSet(memory_);
  out.allow = blocklist::DomainSet(memory_);
  out.blockPatterns = blocklist::PatternSet(memory_);
  out.allowPatterns = blocklist::PatternSet(memory_);
  return out.block.reserve(block.count()) && out.allow.reserve(allow.count() + TimedAllowTable::kMax) &&
         out.blockPatterns.reserve(block.patterns()) && out.allowPatterns.reserve(allow.patterns());
}

void RuleStore::publish(Sets& sets) {
  const auto fill = [](const RuleList& list, blocklist::DomainSet& names, blocklist::PatternSet& patterns) {
    for (const Rule r : list) {
      if (isPattern(r.text, r.len))
        patterns.add(r.text, r.len);
      else
        names.add(r.text, r.len);
    }
  };
  fill(*block_, sets.block, sets.blockPatterns);
  fill(*allow_, sets.allow, sets.allowPatterns);
  if (timed_) timed_->forEachActive([&](const char* d, size_t len) { sets.allow.add(d, len); });
  sets.block.finalize();
  sets.allow.finalize();
  matcher_.setCustom(std::move(sets.block), std::move(sets.allow), std::move(sets.blockPatterns),
                     std::move(sets.allowPatterns));
  setsRevision_++;
  stale_ = false;
}

void RuleStore::republish() {
  Sets sets;
  if (reserve(*block_, *allow_, sets)) {
    publish(sets);
  } else {
    stale_ = true;
  }
}

bool RuleStore::install(RuleListPtr block, RuleListPtr allow, const TimedText* timed) {
  Sets sets;
  if (!reserve(*block, *allow, sets)) return false;
  take(std::move(block), std::move(allow), timed, nullptr, std::move(sets));
  return true;
}

void RuleStore::take(RuleListPtr block, RuleListPtr allow, const TimedText* timed,
                     const TimedAllowTable::Edit* edit, Sets sets) {
  TimedAllowTable::Tick t;
  {
    std::lock_guard<hal::ILock> g(listsLock_);
    block_.swap(block);  // the old lists are freed after the lock
    allow_.swap(allow);
    if (timed && timed_) timed_->parse(timed->data, timed->len);
    if (timed) timedRead_ = timed->len;
    dropReplaced();
    // What ended during a save is out of the table before the sets are filled from it.
    // One reading of the clock: tick and edit must agree on what is over.
    const AllowClock now = readAllowClock(clock_);
    t = tickLocked(now);
    if (edit) timed_->apply(*edit, now.nowMs);
    publish(sets);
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
  Sets sets;
  if (!reserve(*block_, *allow_, sets)) return noMemory("reading the timed allow rules");
  TimedText text;
  const RuleStatus st = readTimed(text);
  // Instead of the part from an earlier read, which stays if this one gave no more.
  if (st == RuleStatus::kOk || text.len > timedRead_) take(block_, allow_, &text, nullptr, std::move(sets));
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
  if (!reserve(*block_, *allow_, sets)) return noMemory("changing the timed allow rules");
  const RuleStatus st = edit.save ? writeTimed(&edit) : RuleStatus::kOk;
  if (st == RuleStatus::kOk) take(block_, allow_, nullptr, &edit, std::move(sets));
  return st;
}

RuleStatus RuleStore::writeTimed(const TimedAllowTable::Edit* edit, util::SaveMode mode) {
  constexpr size_t kCap = TimedAllowTable::kMaxTextBytes;
  TimedText text;
  uint32_t changes = 0;
  if (timed_) {  // else there is no rule
    text.data = memory_.alloc ? static_cast<char*>(memory_.alloc(kCap)) : nullptr;
    if (!text.data) return noMemory("saving the timed allow rules");
    std::lock_guard<hal::ILock> g(listsLock_);
    text.len = timed_->serialize(edit, clock_.monotonicMs(), text.data, kCap);
    changes = timed_->changes();
  }
  const bool ok = timedFile_.save(text.data, text.len, mode);
  release(text);
  if (!ok) {
    log_.log(hal::LogLevel::kError, kTag, "cannot write the timed allow rules to flash");
    return RuleStatus::kNotSaved;
  }
  std::lock_guard<hal::ILock> g(listsLock_);
  if (timed_) timed_->markSaved(changes);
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
  if (timed_)
    t = timed_->tick(now, [this](const char* d, size_t len) {
      if (allow_->contains({d, len})) return;  // a permanent rule needs that hash
      matcher_.dropAllow(blocklist::hashDomain(d, len));
      setsRevision_++;
    });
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
    if (t.started || stale_) republish();
    stale = stale_;
  }
  if (stale != staleLogged_) {
    staleLogged_ = stale;
    log_.log(stale ? hal::LogLevel::kError : hal::LogLevel::kInfo, kTag,
             stale ? "out of memory: a timed allow rule can't start yet, trying again"
                   : "all timed allow rules apply again");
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
  // match() can read flash, so not under the lock. If the published sets changed meanwhile,
  // the rule that matched may be gone: look again.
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
    if (!allow || trace.offset == blocklist::MatchTrace::kNoRule) return m;  // a pattern has no end
    std::lock_guard<hal::ILock> g(listsLock_);
    m.timed = timed_ &&
              timed_->active(name + trace.offset, len - trace.offset, clock_.monotonicMs(), m.secondsLeft);
    if (setsRevision_ == revision) break;
  }
  return m;
}

RuleListPtr RuleStore::list(bool allow) const {
  std::lock_guard<hal::ILock> g(listsLock_);
  return allow ? allow_ : block_;
}

RuleListPtr RuleStore::complete(bool allow, RuleStatus* why) {
  const RuleStatus st = ready(allow);
  if (why) *why = st;
  return st == RuleStatus::kOk ? list(allow) : nullptr;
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
