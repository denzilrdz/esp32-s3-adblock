#include "family/profile_store.h"

#include <algorithm>
#include <cstring>
#include <mutex>

namespace family {

using hal::LogLevel;
using Guard = std::lock_guard<hal::ILock>;

namespace {
constexpr const char* kTag = "family";
}

bool ProfileStore::begin() {
  use(makeProfileTable(memory_));
  if (!table_) {
    log_.log(LogLevel::kError, kTag, "out of memory for profiles");
    return false;
  }
  load(true);
  return true;
}

ProfileStore::Read ProfileStore::load(bool boot) {
  util::TextBlock text(memory_);
  size_t len = 0;
  bool noMemory = false;
  const util::LoadResult r = file_.load([&](const char* p, size_t n) {
    len += n;
    if (len > ProfileTable::kMaxTextBytes) return true;  // no firmware writes that: ignored below
    noMemory = !text.reserve(ProfileTable::kMaxTextBytes) || !text.append(p, n);
    return !noMemory;
  });
  bool ok = r != util::LoadResult::kFailed;
  const bool tooLarge = len > ProfileTable::kMaxTextBytes;
  ProfileTablePtr next;
  if (ok || boot) {
    next = makeProfileTable(memory_);
    if (!next) {
      ok = false;
      noMemory = true;
      file_.markIncomplete();
    }
  }
  incomplete_ = !ok;
  if (!ok)
    log_.log(LogLevel::kError, kTag, noMemory ? "out of memory reading %s" : "cannot read all of %s", kPath);
  if (tooLarge)
    log_.log(LogLevel::kWarn, kTag, "%s too large (%u bytes): ignored", kPath, static_cast<unsigned>(len));
  if (next) {
    if (text.size() && !tooLarge)
      next->parse(text.data(), ok ? text.size() : util::wholeLines(text.data(), text.size()));
    use(next);
    if (next->size())
      log_.log(LogLevel::kInfo, kTag, "%u profile(s) for %u device(s)", static_cast<unsigned>(next->size()),
               static_cast<unsigned>(next->devices()));
  }
  return ok ? Read::kOk : noMemory ? Read::kNoMemory : Read::kDamaged;
}

dns::FamilyStep ProfileStore::look(uint8_t profile, const dns::Query& q, dns::RewriteAnswer& rewrite,
                                   Explained* explained) const {
  Guard g(lock_);
  const int at = table_ ? table_->indexOf(profile) : -1;
  if (at < 0) return dns::FamilyStep::kNone;  // removed a moment ago
  const Profile& p = table_->at(static_cast<size_t>(at));
  const Closed& closed = states_.at[at];
  return explained ? family::explain(p, closed, q.qname, q.qnameLen, rewrite, *explained)
                   : judge(p, closed.by, q.qname, q.qnameLen, rewrite);
}

uint8_t ProfileStore::profileOf(const uint8_t* mac, uint32_t ip) const {
  Guard g(lock_);
  return table_ ? table_->profileOf(mac, ip) : kEveryoneId;
}

Closed ProfileStore::closed(size_t index) const {
  Guard g(lock_);
  return index < ProfileTable::kMaxProfiles ? states_.at[index] : Closed{};
}

ProfileTablePtr ProfileStore::copy(Status* why) const {
  const ProfileTablePtr c = table_ ? makeProfileTable(memory_, table_.get()) : nullptr;
  if (why) *why = !c ? Status::kNoMemory : incomplete_ ? Status::kNotLoaded : Status::kOk;
  return c;
}

// ---- Edits

ProfileStore::States ProfileStore::reckon(const ProfileTable& t) const {
  States s;
  for (size_t i = 0; i < t.size(); i++) s.at[i] = closedNow(t.at(i), clock_);
  return s;
}

void ProfileStore::use(const ProfileTablePtr& next) {
  if (!next) return;
  const States states = reckon(*next);
  ProfileTablePtr old = next;  // freed after the lock
  Guard g(lock_);
  old.swap(table_);
  states_ = states;
  generation_.fetch_add(1, std::memory_order_release);
}

bool ProfileStore::write(const ProfileTable& t, util::SaveMode mode) {
  char* const text = memory_.alloc ? static_cast<char*>(memory_.alloc(ProfileTable::kMaxTextBytes)) : nullptr;
  const bool ok = text && file_.save(text, t.serialize(text, ProfileTable::kMaxTextBytes), mode);
  if (!ok) log_.log(LogLevel::kError, kTag, text ? "cannot save %s" : "out of memory saving %s", kPath);
  if (text) memory_.release(text);
  return ok;
}

Status ProfileStore::commit(const ProfileTablePtr& next, util::SaveMode mode) {
  if (!write(*next, mode)) return Status::kNotSaved;
  incomplete_ = false;
  use(next);
  return Status::kOk;
}

template <typename Fn>
Status ProfileStore::edit(Fn change) {
  if (!table_) return Status::kNoMemory;
  if (!loaded()) return Status::kNotLoaded;
  const ProfileTablePtr next = makeProfileTable(memory_, table_.get());
  if (!next) return Status::kNoMemory;
  const Status st = change(*next);
  return st == Status::kOk ? commit(next, util::SaveMode::kEdit) : st;
}

Status ProfileStore::put(const Profile& p, uint8_t& id, const Device* devices, size_t deviceCount) {
  return edit([&](ProfileTable& t) {
    const int before = p.id ? t.indexOf(p.id) : -1;
    const int64_t paused = before < 0 ? 0 : t.at(static_cast<size_t>(before)).pausedUntil;
    const Status st = t.put(p, id);
    if (st != Status::kOk) return st;
    t.setPause(static_cast<size_t>(t.indexOf(id)), paused);
    return devices ? t.setDevices(id, devices, deviceCount) : st;
  });
}

Status ProfileStore::remove(uint8_t id, size_t& devices) {
  size_t n = 0;
  const Status st = edit([&](ProfileTable& t) { return t.remove(id, n); });
  devices = st == Status::kOk ? n : 0;
  return st;
}

Status ProfileStore::assign(const Device& d) {
  return edit([&](ProfileTable& t) { return t.assign(d); });
}

Status ProfileStore::pause(uint8_t id, uint32_t minutes) {
  if (minutes > kMaxPauseMinutes && minutes != kUntilResumed) return Status::kBadPause;
  int64_t until = 0;
  if (minutes == kUntilResumed) {
    until = kUntilEnded;
  } else if (minutes) {
    if (!clock_.wallClockSynced()) return Status::kNoClock;
    until = clock_.unixTime() + int64_t{minutes} * 60;
  }
  return edit([&](ProfileTable& t) {
    const int at = t.indexOf(id);
    if (at < 0) return Status::kNotFound;
    t.setPause(static_cast<size_t>(at), until);
    return Status::kOk;
  });
}

Status ProfileStore::replaceAll(const ProfileTable& next) {
  const ProfileTablePtr t = table_ ? makeProfileTable(memory_, &next) : nullptr;
  if (!t) return Status::kNoMemory;
  if (file_.loadIncomplete()) load(false);  // its pauses count if it can be read by now
  for (size_t i = 0; i < t->size(); i++) {
    const int now = table_->indexOf(t->at(i).name, t->at(i).nameLen);
    t->setPause(i, now < 0 ? 0 : table_->at(static_cast<size_t>(now)).pausedUntil);
  }
  return commit(t, util::SaveMode::kReplace);
}

ProfileStore::StartAgain ProfileStore::startAgain() {
  if (!table_) return StartAgain::kNoMemory;
  if (!file_.loadIncomplete()) return StartAgain::kNotNeeded;
  const Read r = load(false);
  if (r == Read::kOk) return StartAgain::kReadable;
  if (r == Read::kNoMemory) return StartAgain::kNoMemory;
  if (!write(*table_, util::SaveMode::kReplace)) return StartAgain::kNotSaved;
  incomplete_ = false;
  log_.log(LogLevel::kWarn, kTag, "%s could not be read: replaced by the %u profile(s) that were read", kPath,
           static_cast<unsigned>(table_->size()));
  return StartAgain::kDone;
}

// ---- Maintenance

void ProfileStore::tick(bool now) {
  const bool synced = clock_.wallClockSynced();
  const int64_t t = synced ? clock_.unixTime() : 0;
  if (!now && reckoned_ && reckonedFor_ == generation() && synced == synced_ && t < checkAt_ &&
      t >= reckonedAt_)
    return;
  ProfileTablePtr table;  // keeps it while an edit puts another one in its place
  uint32_t gen;
  {
    Guard g(lock_);
    table = table_;
    gen = generation();
  }
  if (!table) return;
  const States states = reckon(*table);  // hundreds of local times: not under the lock
  {
    Guard g(lock_);
    if (table != table_) return;  // the edit has reckoned too; the next tick looks again
    states_ = states;
  }
  reckoned_ = true;
  reckonedFor_ = gen;
  synced_ = synced;
  reckonedAt_ = t;
  checkAt_ = t + 3600;
  for (size_t i = 0; i < table->size(); i++) checkAt_ = std::min(checkAt_, states.at[i].checkAt);
}

bool ProfileStore::learn(const uint8_t* mac, uint32_t ip) {
  if (!table_ || !ip || file_.loadIncomplete()) return true;
  bool news = false;
  for (size_t i = 0; i < table_->devices() && !news; i++) {
    const Device& d = table_->device(i);
    const bool same = d.hasMac && !memcmp(d.mac, mac, 6);
    news = same != (d.ip == ip);  // its own address is new, or another entry has this one
  }
  if (!news) return true;
  if (retryAtMs_ && clock_.monotonicMs() < retryAtMs_) return false;
  const Status st = edit([&](ProfileTable& t) {
    t.learn(mac, ip);
    return Status::kOk;
  });
  retryAtMs_ = st == Status::kOk ? 0 : clock_.monotonicMs() + kRetryMs;
  return st == Status::kOk;
}

}  // namespace family
