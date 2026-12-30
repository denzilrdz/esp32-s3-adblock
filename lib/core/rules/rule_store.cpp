#include "rules/rule_store.h"

#include <mutex>
#include <utility>

namespace rules {

namespace {

constexpr const char* kTag = "rules";
constexpr uint8_t kSkipped = 1, kBlockIncomplete = 2, kAllowIncomplete = 4;

const char* listName(bool allow) {
  return allow ? "allow" : "block";
}

}  // namespace

RuleStore::RuleStore(hal::IFileSystem& fs, util::Pacing pacing, util::Memory memory,
                     blocklist::Matcher& matcher, hal::ILock& listsLock, hal::ILogger& log)
    : memory_(memory),
      matcher_(matcher),
      listsLock_(listsLock),
      log_(log),
      blockFile_(fs, "/custom.txt", pacing),
      allowFile_(fs, "/allow.txt", pacing),
      block_(std::make_shared<RuleList>(memory)),
      allow_(block_) {}

void RuleStore::begin(bool load) {
  RuleListPtr block, allow;
  Sets sets;
  if (load) {
    read(false, block);
    read(true, allow);
    if (buildSets(*block, *allow, sets)) {
      apply(std::move(block), std::move(allow), std::move(sets));
      noteProblems();
      return;
    }
  }
  blockFile_.skipLoad();
  allowFile_.skipLoad();
  skipped_ = blockFile_.loadIncomplete() || allowFile_.loadIncomplete();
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
    const RuleStatus block = retry(false), allow = retry(true);
    return block != RuleStatus::kOk ? block : allow;
  }
  RuleListPtr block, allow;
  Sets sets;
  const RuleStatus b = read(false, block);
  const RuleStatus a = b == RuleStatus::kNoMemory ? b : read(true, allow);
  if (a == RuleStatus::kNoMemory || !buildSets(*block, *allow, sets)) {
    log_.log(hal::LogLevel::kError, kTag, "out of memory: the custom rules stay off");
    return RuleStatus::kNoMemory;
  }
  apply(std::move(block), std::move(allow), std::move(sets));
  skipped_ = false;
  noteProblems();
  log_.log(hal::LogLevel::kInfo, kTag, "custom rules loaded: %u block, %u allow",
           static_cast<unsigned>(block_->count()), static_cast<unsigned>(allow_->count()));
  return b != RuleStatus::kOk ? b : a;
}

RuleStatus RuleStore::retry(bool allow) {
  if (!file(allow).loadIncomplete()) return RuleStatus::kOk;
  RuleListPtr next;
  RuleStatus st = read(allow, next);
  if (st != RuleStatus::kOk) return st;  // keep the part from the start
  const RuleListPtr block = allow ? block_ : next, other = allow ? next : allow_;
  Sets sets;
  if (!buildSets(*block, *other, sets)) {
    file(allow).markIncomplete();
    return RuleStatus::kNoMemory;
  }
  apply(block, other, std::move(sets));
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
  RuleStatus st = ready(allow);
  if (st != RuleStatus::kOk) return st;
  RuleListPtr next;
  st = withoutRule(allow ? *allow_ : *block_, r, next);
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
  if (!buildSets(*block, *other, sets)) {
    log_.log(hal::LogLevel::kError, kTag, "out of memory changing the %s rules", listName(allow));
    return RuleStatus::kNoMemory;
  }
  if (!file(allow).save(next->text(), next->bytes(), mode)) {
    log_.log(hal::LogLevel::kError, kTag, "cannot write the %s rules to flash", listName(allow));
    return RuleStatus::kNotSaved;
  }
  apply(std::move(block), std::move(other), std::move(sets));
  noteProblems();
  return RuleStatus::kOk;
}

bool RuleStore::buildSets(const RuleList& block, const RuleList& allow, Sets& out) const {
  const auto build = [this](const RuleList& list, blocklist::DomainSet& set) {
    set = blocklist::DomainSet(memory_);
    if (!set.reserve(list.count())) return false;
    for (const Rule r : list) set.add(r.text, r.len);
    set.finalize();
    return set.ok();
  };
  return build(block, out.block) && build(allow, out.allow);
}

void RuleStore::apply(RuleListPtr block, RuleListPtr allow, Sets sets) {
  {
    std::lock_guard<hal::ILock> g(listsLock_);
    block_.swap(block);  // the old lists are freed after the lock
    allow_.swap(allow);
  }
  matcher_.setCustom(std::move(sets.block), std::move(sets.allow));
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
  }
  problems_.store(p);
}

RuleProblems RuleStore::problems() const {
  const uint8_t p = problems_.load();
  RuleProblems out;
  out.skipped = (p & kSkipped) != 0;
  out.blockIncomplete = (p & kBlockIncomplete) != 0;
  out.allowIncomplete = (p & kAllowIncomplete) != 0;
  return out;
}

}  // namespace rules
