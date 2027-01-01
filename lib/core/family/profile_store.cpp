#include "family/profile_store.h"

#include <algorithm>
#include <cstring>
#include <mutex>

namespace family {

using hal::LogLevel;
using Guard = std::lock_guard<hal::ILock>;

namespace {

constexpr const char* kTag = "family";

bool sameHost(const char* name, size_t len, const char* host) {
  for (size_t i = 0; i < len; i++)
    if (!host[i] || dns::asciiLower(static_cast<uint8_t>(host[i])) != static_cast<uint8_t>(name[i]))
      return false;
  return len && !host[len];
}

}  // namespace

bool ProfileStore::begin(const char* ownName) {
  ownName_ = ownName;
  use(makeProfileTable(memory_));
  if (!table_) {
    incomplete_ = true;
    log_.log(LogLevel::kError, kTag, "out of memory for profiles");
    return false;
  }
  load(true);
  return true;
}

// What can be read applies, whatever is wrong with the rest: better some limits than none. After
// boot only if that is more than before.
ProfileStore::Read ProfileStore::load(bool boot) {
  constexpr size_t kMax = ProfileTable::kMaxTextBytes;
  util::TextBlock text(memory_);
  size_t len = 0;
  bool noMemory = false;
  const util::LoadResult r = file_.load([&](const char* p, size_t n) {
    const size_t room = len < kMax ? kMax - len : 0;
    len += n;
    noMemory = !text.reserve(kMax) || !text.append(p, std::min(n, room));
    return !noMemory;
  });
  const bool whole = r != util::LoadResult::kFailed && len <= kMax;
  const size_t usable = whole ? text.size() : util::wholeLines(text.data(), text.size());
  ProfileTablePtr next = makeProfileTable(memory_);
  bool ok = false;
  if (!next)
    noMemory = true;
  else
    ok = r == util::LoadResult::kMissing || (next->parse(text.data(), usable) && whole);
  if (!ok) {
    file_.markIncomplete();
    log_.log(
        LogLevel::kError, kTag,
        noMemory ? "out of memory reading %s" : "%s is damaged or from newer firmware: limits may be missing",
        kPath);
  }
  incomplete_ = !ok;
  if (next && (ok || boot || usable > readBytes_)) {
    readBytes_ = usable;
    use(next);
    if (next->size())
      log_.log(LogLevel::kInfo, kTag, "%u profile(s) for %u device(s)", static_cast<unsigned>(next->size()),
               static_cast<unsigned>(next->devices()));
  }
  return ok ? Read::kOk : noMemory ? Read::kNoMemory : Read::kDamaged;
}

dns::FamilyStep ProfileStore::look(uint8_t profile, const dns::Query& q, dns::RewriteAnswer& rewrite,
                                   Explained* explained) const {
  static const Closed kOpen;
  Guard g(lock_);
  const int at = table_ ? table_->indexOf(profile) : -1;
  if (at < 0) return dns::FamilyStep::kNone;  // removed a moment ago
  const Profile& p = table_->at(static_cast<size_t>(at));
  const Closed& closed = sameHost(q.qname, q.qnameLen, ownName_) ? kOpen : closed_[at];
  return explained ? family::explain(p, closed, q.qname, q.qnameLen, rewrite, *explained)
                   : judge(p, closed.by, q.qname, q.qnameLen, rewrite);
}

dns::ProfileStep ProfileStore::decideTarget(uint8_t profile, const char* name, size_t len,
                                            Explained* out) const {
  Guard g(lock_);
  const int at = table_ ? table_->indexOf(profile) : -1;
  if (at < 0) return dns::ProfileStep::kNone;
  const Profile& p = table_->at(static_cast<size_t>(at));
  if (out) {
    out->id = p.id;
    memcpy(out->profile, p.name, p.nameLen + size_t{1});
  }
  return judgeTarget(p, name, len, out ? &out->trace : nullptr);
}

uint8_t ProfileStore::profileOf(const clients::DeviceKey& k, clients::DeviceTie& tie) const {
  if (!size_) return kEveryoneId;
  Guard g(lock_);
  const Device* d = table_->match(k);
  if (!d) return kEveryoneId;
  tie = *d;
  return d->profile;
}

bool ProfileStore::shared(const uint8_t* mac) const {
  if (!size_) return false;
  Guard g(lock_);
  return table_->shared(mac);
}

bool ProfileStore::onlyFor(const uint8_t* mac, uint32_t ip) const {
  if (!size_) return true;
  Guard g(lock_);
  return table_->onlyFor(mac, ip);
}

Closed ProfileStore::closed(size_t index) const {
  Guard g(lock_);
  return index < ProfileTable::kMaxProfiles ? closed_[index] : Closed{};
}

bool ProfileStore::describe(uint8_t id, char (&name)[clients::kMaxNameBytes + 1], Closure& now) const {
  name[0] = 0;
  now = Closure{};
  Guard g(lock_);
  const int at = table_ ? table_->indexOf(id) : -1;
  if (at < 0) return false;
  const Profile& p = table_->at(static_cast<size_t>(at));
  memcpy(name, p.name, p.nameLen + size_t{1});
  now = closed_[at];
  return true;
}

bool ProfileStore::mayPauseList(uint8_t id) const {
  if (incomplete_) return false;
  if (id == kEveryoneId) return true;
  Guard g(lock_);
  const int at = table_ ? table_->indexOf(id) : -1;
  return at >= 0 && table_->at(static_cast<size_t>(at)).helpPause;
}

ProfileTablePtr ProfileStore::copy(Status* why) const {
  const ProfileTablePtr c = table_ ? makeProfileTable(memory_, table_.get()) : nullptr;
  if (why) *why = !c ? Status::kNoMemory : incomplete_ ? Status::kNotLoaded : Status::kOk;
  return c;
}

// ---- Edits

void ProfileStore::use(const ProfileTablePtr& next) {
  if (!next) return;
  for (size_t i = 0; i < next->size(); i++) nextClosed_[i] = closedNow(next->at(i), clock_);
  ProfileTablePtr old = next;  // freed after the lock
  Guard g(lock_);
  old.swap(table_);
  std::copy(nextClosed_, nextClosed_ + table_->size(), closed_);
  size_ = table_->size();
  generation_.fetch_add(1, std::memory_order_release);
}

bool ProfileStore::write(const ProfileTable& t, util::SaveMode mode) {
  char* const text = memory_.alloc ? static_cast<char*>(memory_.alloc(ProfileTable::kMaxTextBytes)) : nullptr;
  const bool ok = text && file_.save(text, t.serialize(text, ProfileTable::kMaxTextBytes), mode);
  if (ok) {
    found_ = moved_ = false;
    savedMs_ = clock_.monotonicMs();
  } else {
    log_.log(LogLevel::kError, kTag, text ? "cannot save %s" : "out of memory saving %s", kPath);
  }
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
Status ProfileStore::edit(uint8_t id, const char* was, Fn change) {
  if (!table_) return Status::kNoMemory;
  if (!loaded()) return Status::kNotLoaded;
  if (id != kEveryoneId && was) {
    const int at = table_->indexOf(id);
    if (at < 0) return Status::kNotFound;
    if (strcmp(table_->at(static_cast<size_t>(at)).name, was) != 0) return Status::kNotTheSame;
  }
  const ProfileTablePtr next = makeProfileTable(memory_, table_.get());
  if (!next) return Status::kNoMemory;
  const Status st = change(*next);
  return st == Status::kOk ? commit(next, util::SaveMode::kEdit) : st;
}

Status ProfileStore::identify(clients::DeviceStore& seen, clients::DeviceKey* devices, size_t n) const {
  for (size_t i = 0; i < n; i++) {
    clients::DeviceKey known;
    const clients::DeviceStatus st = seen.identify(devices[i], known);
    if (st == clients::DeviceStatus::kNoMemory) return Status::kNoMemory;
    if (st == clients::DeviceStatus::kOk) {
      devices[i] = known;
      continue;
    }
    bool have = false;
    Guard g(lock_);  // learn() changes devices where they are
    for (size_t d = 0; table_ && !have && d < table_->devices(); d++)
      have = !table_->device(d).byAddress() && table_->device(d).sameMac(devices[i].mac);
    if (!have) return Status::kSharedDevice;
  }
  return Status::kOk;
}

size_t sharedMacs(const ProfileTable& t, clients::DeviceStore& seen, char (&first)[clients::kMacText]) {
  size_t n = 0;
  for (size_t i = 0; i < t.devices(); i++) {
    const Device& d = t.device(i);
    if (d.byAddress()) continue;
    clients::DeviceKey known;
    if (seen.identify(d.key(), known) == clients::DeviceStatus::kShared && n++ == 0) formatDevice(d, first);
  }
  return n;
}

Status ProfileStore::put(const Profile& p, uint8_t& id, const clients::DeviceKey* devices, size_t deviceCount,
                         const char* was) {
  return edit(p.id, was, [&](ProfileTable& t) {
    const int before = p.id ? t.indexOf(p.id) : -1;
    const int64_t paused = before < 0 ? 0 : t.at(static_cast<size_t>(before)).pausedUntil;
    const Status st = t.put(p, id);
    if (st != Status::kOk) return st;
    t.setPause(static_cast<size_t>(t.indexOf(id)), paused);
    return devices ? t.setDevices(id, devices, deviceCount) : st;
  });
}

Status ProfileStore::remove(uint8_t id, size_t& devices, const char* was) {
  size_t n = 0;
  const Status st = edit(id, was, [&](ProfileTable& t) { return t.remove(id, n); });
  devices = st == Status::kOk ? n : 0;
  return st;
}

Status ProfileStore::assign(uint8_t profile, const clients::DeviceKey& k, const char* was) {
  return edit(profile, was, [&](ProfileTable& t) { return t.assign(profile, k); });
}

Status ProfileStore::pause(uint8_t id, uint32_t minutes, const char* was) {
  if (minutes > kMaxPauseMinutes && minutes != kUntilResumed) return Status::kBadPause;
  int64_t until = 0;
  if (minutes == kUntilResumed) {
    until = kUntilEnded;
  } else if (minutes) {
    if (!clock_.wallClockSynced()) return Status::kNoClock;
    until = clock_.unixTime() + int64_t{minutes} * 60;
  }
  return edit(id, was, [&](ProfileTable& t) {
    const int at = t.indexOf(id);
    if (at < 0) return Status::kNotFound;
    t.setPause(static_cast<size_t>(at), until);
    return Status::kOk;
  });
}

// A pause must not end because a profile got another name. A new one is an old one whose name is gone if they
// have a device in common; the longest pause counts if there are several.
int64_t ProfileStore::pauseOfRenamed(const ProfileTable& next, size_t i) const {
  const auto longer = [](int64_t a, int64_t b) { return b != kUntilEnded && (a == kUntilEnded || a > b); };
  int64_t until = 0;
  for (size_t k = 0; k < table_->devices(); k++) {
    const Device& was = table_->device(k);
    const int from = table_->indexOf(was.profile);
    if (from < 0) continue;
    const Profile& old = table_->at(static_cast<size_t>(from));
    if (!longer(old.pausedUntil, until) || next.indexOf(old.name, old.nameLen) >= 0) continue;
    for (size_t n = 0; n < next.devices(); n++)
      if (next.indexOf(next.device(n).profile) == static_cast<int>(i) && next.device(n).sameDevice(was))
        until = old.pausedUntil;
  }
  return until;
}

Status ProfileStore::replaceAll(const ProfileTable& next) {
  const ProfileTablePtr t = table_ ? makeProfileTable(memory_, &next) : nullptr;
  if (!t) return Status::kNoMemory;
  if (file_.loadIncomplete()) load(false);  // its pauses count if it can be read by now
  for (size_t i = 0; i < t->size(); i++) {
    const int now = table_->indexOf(t->at(i).name, t->at(i).nameLen);
    t->setPause(i, now < 0 ? pauseOfRenamed(*t, i) : table_->at(static_cast<size_t>(now)).pausedUntil);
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
  // 0 without a clock, so that gaining or losing it is a jump like any other.
  const int64_t t = clock_.wallClockSynced() ? clock_.unixTime() : 0;
  if (!now && reckoned_ && reckonedFor_ == generation() && t < checkAt_ && t >= reckonedAt_) return;
  ProfileTablePtr table;  // keeps it while an edit puts another one in its place
  uint32_t gen;
  {
    Guard g(lock_);
    table = table_;
    gen = generation();
  }
  if (!table) return;
  reckoned_ = false;
  checkAt_ = t + 3600;
  for (size_t i = 0; i < table->size(); i++) {
    const Closed c = closedNow(table->at(i), clock_);  // dozens of local times: not under the lock
    checkAt_ = std::min(checkAt_, c.checkAt);
    Guard g(lock_);
    if (table != table_) return;  // the edit has reckoned too; the next tick looks again
    closed_[i] = c;
  }
  reckoned_ = true;
  reckonedFor_ = gen;
  reckonedAt_ = t;
}

// closedNow() skips such a pause, but only until its end is near.
void ProfileStore::endPausesByMistake() {
  const auto isOne = [&](size_t i) { return pausedByMistake(table_->at(i), clock_); };
  size_t i = 0;
  while (i < table_->size() && !isOne(i)) i++;
  if (i == table_->size() || clock_.monotonicMs() < retryAtMs_) return;
  const ProfileTablePtr next = makeProfileTable(memory_, table_.get());
  if (next)
    for (; i < next->size(); i++)
      if (isOne(i)) next->setPause(i, 0);
  if (next && incomplete_)
    use(next);  // the file stays as it is
  else if (!next || commit(next, util::SaveMode::kEdit) != Status::kOk)
    retryAtMs_ = clock_.monotonicMs() + kRetryMs;
}

void ProfileStore::learn(clients::DeviceStore& seen) {
  if (!table_) return;
  endPausesByMistake();
  if (!table_->devices()) return;
  clients::SeenDevice d;
  bool news = false;
  for (size_t i = 0; seen.seen(i, d); i++) {
    if (!d.key.hasMac) continue;
    Guard g(lock_);  // for one device: the DNS tasks wait for it
    bool changed = d.sharingEnded && table_->endSharing(d.key.mac);
    const ProfileTable::News n = table_->learn(d.key, d.settled);
    found_ |= n == ProfileTable::News::kFound;
    changed |= n != ProfileTable::News::kNone;
    news |= changed;
  }
  if (news) {
    moved_ = true;
    generation_.fetch_add(1, std::memory_order_release);
  }
  const uint64_t now = clock_.monotonicMs();
  if ((!found_ && (!moved_ || now - savedMs_ < kSaveMovesMs)) || now < retryAtMs_ || file_.loadIncomplete())
    return;
  if (!write(*table_, util::SaveMode::kEdit)) retryAtMs_ = now + kRetryMs;
}

}  // namespace family
