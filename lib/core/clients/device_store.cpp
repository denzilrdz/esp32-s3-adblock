#include "clients/device_store.h"

#include <cstring>
#include <initializer_list>
#include <mutex>
#include <new>

namespace clients {

using hal::LogLevel;
using Guard = std::lock_guard<hal::ILock>;

namespace {

constexpr const char* kTag = "clients";
constexpr uint32_t kRetrySaveMs = 60000;

constexpr size_t kTextBytes = DeviceList::kMaxNamesText > DeviceList::kMaxBansText ? DeviceList::kMaxNamesText
                                                                                   : DeviceList::kMaxBansText;

const char* what(bool bans) {
  return bans ? "/banned.txt" : "/devices.txt";
}

}  // namespace

DeviceStore::~DeviceStore() {
  if (!t_) return;
  t_->~Tables();
  memory_.release(t_);
}

bool DeviceStore::begin(IAddressChanges* changes, const IDeviceProfiles* profiles) {
  changes_ = changes;
  profiles_ = profiles;
  void* p = memory_.alloc ? memory_.alloc(sizeof(Tables)) : nullptr;
  if (!p) {
    log_.log(LogLevel::kError, kTag, "out of memory for the devices: bans don't work");
    incomplete_[false] = incomplete_[true] = true;
    return false;
  }
  t_ = new (p) Tables();
  load(true, true);
  load(false, true);
  return true;
}

DeviceStatus DeviceStore::load(bool bans, bool boot) {
  util::SafeFile& f = file(bans);
  const size_t cap = bans ? DeviceList::kMaxBansText : DeviceList::kMaxNamesText;
  util::TextBlock text(memory_);
  bool noMemory = false, cut = false;
  const util::LoadResult r = f.load([&](const char* p, size_t n) {
    if (n > cap - text.size()) {  // no firmware writes more
      n = cap - text.size();
      cut = true;
    }
    noMemory = !text.reserve(cap) || !text.append(p, n);
    return !noMemory;
  });
  if (r == util::LoadResult::kMissing) return DeviceStatus::kOk;  // boot: the list is empty
  bool ok = r != util::LoadResult::kFailed;
  const size_t len = !text.size() ? 0 : ok && !cut ? text.size() : util::wholeLines(text.data(), text.size());
  DeviceListPtr read, next;
  if (ok || boot || len > readBytes_[bans]) {
    read = makeDeviceList(memory_);
    next = copy();
    if (!read || !next) {
      ok = false;
      noMemory = true;
    } else {
      const char* data = len ? text.data() : "";
      const bool clean = (bans ? read->parseBans(data, len) : read->parseNames(data, len)) && !cut;
      if (bans)
        ok &= clean;  // a device may be online that the owner banned
      else if (!clean)
        log_.log(LogLevel::kWarn, kTag, "damaged or excess lines of %s left out", what(bans));
    }
  }
  if (!ok) {
    f.markIncomplete();
    log_.log(LogLevel::kError, kTag,
             noMemory ? "out of memory reading %s" : "cannot read all of %s: some may be missing",
             what(bans));
  }
  incomplete_[bans] = !ok;
  if (read && next) {
    readBytes_[bans] = len;
    if (bans)
      next->takeBans(*read);
    else
      next->takeNames(*read);
    apply(*next);
  }
  return ok ? DeviceStatus::kOk : noMemory ? DeviceStatus::kNoMemory : DeviceStatus::kNotLoaded;
}

// ---- DNS tasks ----------------------------------------------------------------------------

bool DeviceStore::checkDue(const ClientEntry& e, uint64_t nowMs) const {
  if (!e.checked) return true;
  const bool quick = e.misses > 0 && e.misses < kQuickTries;
  return nowMs - e.checkedMs >= (quick ? kRetryMs : kRecheckMs);
}

// The last known address of a device that is somewhere else now says nothing about who is there.
bool DeviceStore::elsewhere(const DeviceTie& t, const DeviceKey& k) const {
  if (t.byAddress() || k.hasMac) return false;
  for (size_t i = 0; i < t_->clients.count(); i++)
    if (t.sameMac(t_->clients.at(i).key.mac) && t_->clients.at(i).key.hasMac) return true;
  return false;
}

const BanEntry* DeviceStore::banOf(const DeviceKey& k) const {
  const int i = t_->list.matchBan(k);
  return i < 0 || elsewhere(t_->list.ban(static_cast<size_t>(i)), k) ? nullptr
                                                                     : &t_->list.ban(static_cast<size_t>(i));
}

const NameEntry* DeviceStore::nameOf(const DeviceKey& k) const {
  const int i = t_->list.matchName(k);
  return i < 0 || elsewhere(t_->list.name(static_cast<size_t>(i)), k)
             ? nullptr
             : &t_->list.name(static_cast<size_t>(i));
}

uint8_t DeviceStore::profileFor(const DeviceKey& k) const {
  DeviceTie tie;
  const uint8_t id = profiles_ ? profiles_->profileOf(k, tie) : 0;
  return id && elsewhere(tie, k) ? 0 : id;
}

bool DeviceStore::learned(DeviceList::Changed c) {
  if (!c.any()) return false;
  learned_[0] += c.names;
  learned_[1] += c.bans;
  listRevision_++;
  return true;
}

// Brings an entry up to date with the list, and the list with what is known about the device.
void DeviceStore::refresh(ClientEntry& e, uint64_t nowMs, uint32_t profilesRevision) {
  if (e.key.hasMac &&
      (t_->list.shared(e.key.mac) || (profiles_ && !e.sharingEnded && profiles_->shared(e.key.mac))))
    ClientDirectory::share(e, nowMs);
  // With a damaged file the line with the MAC of a ban may be lost, and its address somebody else's: tied
  // now, the ban would be on the wrong device for good. Given up for that: until the file is whole again,
  // a device banned by address only gets out of its ban by changing its address.
  learned(t_->list.learn(e.key, e.settled, !bansIncomplete()));
  e.banned = banOf(e.key) != nullptr;
  e.listRevision = listRevision_;
  e.profile = profileFor(e.key);
  e.profilesRevision = profilesRevision;
}

bool DeviceStore::count(ClientEntry& e) {
  if (!e.banned) return false;
  e.blocked++;
  totalBlocked_++;
  return true;
}

bool DeviceStore::checkBanned(uint32_t ip, uint8_t* profile) {
  uint8_t none;
  if (!profile) profile = &none;
  *profile = 0;
  if (!t_ || ClientEntry::isStandIn(ip)) return false;
  const uint64_t now = clock_.monotonicMs();
  const uint32_t profiles = profiles_ ? profiles_->generation() : 0;  // of before: asked again if it changes
  {
    Guard g(lock_);
    ClientEntry& e = t_->clients.obtain(ip, now);
    if (!checkDue(e, now)) {
      e.lastSeenMs = now;
      if (e.listRevision != listRevision_ || e.profilesRevision != profiles) refresh(e, now, profiles);
      *profile = e.profile;
      return count(e);
    }
  }
  uint8_t mac[6];
  const bool found = arp_.macOf(ip, mac);
  ClientDirectory::Identified id;
  bool banned;
  {
    Guard g(lock_);
    ClientEntry* e = &t_->clients.obtain(ip, now);
    if (found) {
      id = t_->clients.identify(ip, mac, now);
      e = id.entry;
      e->misses = 0;
    } else if (e->misses < kQuickTries) {
      e->misses++;
    }
    e->checked = true;
    e->checkedMs = now;
    e->lastSeenMs = now;
    // Only for the device that the owner meant: another one would inherit its ban until it is back.
    if (e->key.shared && t_->list.onlyFor(e->key.mac, ip) &&
        (!profiles_ || profiles_->onlyFor(e->key.mac, ip)) && t_->clients.endSharing(*e, now))
      learned(t_->list.endSharing(e->key.mac));
    if (!e->settled && now - e->heldMs >= ClientDirectory::kSettledMs) {
      e->settled = true;
      e->listRevision = 0;
    }
    if (!e->key.hasMac) e->listRevision = 0;  // depends on where the others are
    if (e->listRevision != listRevision_ || e->profilesRevision != profiles) refresh(*e, now, profiles);
    *profile = e->profile;
    banned = count(*e);
  }
  for (const ClientDirectory::Move& m : id.moves)
    if (changes_ && m.from != m.to) changes_->addressChanged(m.from, m.to);
  return banned;
}

void DeviceStore::record(uint32_t ip, bool blocked) {
  if (!t_ || ClientEntry::isStandIn(ip)) return;
  Guard g(lock_);
  ClientEntry& e = t_->clients.obtain(ip, clock_.monotonicMs());
  (blocked ? e.blocked : e.allowed)++;
  (blocked ? totalBlocked_ : totalAllowed_)++;
}

void DeviceStore::recordRefused(uint32_t ip) {
  if (!t_ || ClientEntry::isStandIn(ip)) return;
  Guard g(lock_);
  if (totalAllowed_) totalAllowed_--;
  totalBlocked_++;
  // While an upstream answered, the device may have lost its entry or changed its address.
  ClientEntry* e = t_->clients.find(ip);
  if (!e || !e->allowed) return;
  e->allowed--;
  e->blocked++;
}

// ---- views --------------------------------------------------------------------------------

bool DeviceStore::isBanned(uint32_t ip) {
  if (!t_) return false;
  Guard g(lock_);
  DeviceKey key;
  if (const ClientEntry* e = t_->clients.find(ip))
    key = e->key;
  else
    key.ip = ip;
  return banOf(key) != nullptr;
}

uint8_t DeviceStore::profileOf(uint32_t ip) {
  if (!t_) return 0;
  Guard g(lock_);
  DeviceKey key;
  key.ip = ip;
  const ClientEntry* e = t_->clients.find(ip);
  return profileFor(e ? e->key : key);
}

DeviceStore::Known DeviceStore::whoIs(uint32_t ip, DeviceKey& out) {
  out = DeviceKey{};
  out.ip = ip;
  if (!t_ || ClientEntry::isStandIn(ip)) return Known::kUnseen;
  Guard g(lock_);
  const ClientEntry* e = t_->clients.find(ip);
  if (!e) return Known::kUnseen;
  out = e->key;
  return e->key.hasMac || e->misses >= kQuickTries ? Known::kYes : Known::kNotYet;
}

bool DeviceStore::seen(size_t i, SeenDevice& out) {
  if (!t_) return false;
  Guard g(lock_);
  if (i >= t_->clients.count()) return false;
  const ClientEntry& e = t_->clients.at(i);
  out.key = e.key;
  if (!e.hasAddress()) out.key.ip = 0;
  out.settled = e.settled;
  out.sharingEnded = e.sharingEnded;
  return true;
}

void DeviceStore::fill(const DeviceKey& k, DeviceView& out) const {
  out.key = k;
  out.banned = banOf(k) != nullptr;
  out.profile = profileFor(k);
  if (const NameEntry* n = nameOf(k)) {
    out.type = n->type;
    memcpy(out.name, n->name, sizeof(out.name));
  }
}

bool DeviceStore::describe(uint32_t ip, DeviceView& out) {
  out = DeviceView{};
  if (!t_ || !ip) return false;
  Guard g(lock_);
  DeviceKey key;
  key.ip = ip;
  if (const ClientEntry* e = t_->clients.find(ip)) {
    out.seen = true;
    out.blocked = e->blocked;
    out.allowed = e->allowed;
    key = e->key;
    if (!e->hasAddress()) key.ip = 0;
    fill(key, out);
    return true;
  }
  const BanEntry* b = banOf(key);
  const NameEntry* n = nameOf(key);
  if (!b && !n) return false;
  fill(b ? b->key() : n->key(), out);
  out.key.ip = ip;
  return true;
}

// The device of a list entry, bans first, unless a client or an earlier entry stands for it.
bool DeviceStore::unseen(size_t i, DeviceView& out) const {
  const DeviceList& l = t_->list;
  const bool ban = i < l.bans();
  const DeviceTie& t = ban ? static_cast<const DeviceTie&>(l.ban(i)) : l.name(i - l.bans());
  for (size_t k = 0; k < i && k < l.bans(); k++)
    if (l.ban(k).sameDevice(t)) return false;
  DeviceKey key = t.key();
  for (size_t k = 0; k < t_->clients.count(); k++) {
    const DeviceKey& c = t_->clients.at(k).key;
    if (t.sees(c)) return false;
    if (c.ip == key.ip) key.ip = 0;  // another device has it now
  }
  out = DeviceView{};
  fill(t.key(), out);
  out.key.ip = key.ip;
  return true;
}

bool DeviceStore::next(size_t& cursor, DeviceView& out) {
  if (!t_) return false;
  uint32_t ip = 0;
  {
    Guard g(lock_);
    if (cursor < t_->clients.count()) ip = t_->clients.at(cursor).key.ip;
  }
  if (ip) {
    cursor++;
    return describe(ip, out);
  }
  if (cursor < ClientDirectory::kMax) cursor = ClientDirectory::kMax;
  for (;;) {
    Guard g(lock_);  // per entry: the DNS tasks wait for it
    const size_t i = cursor++ - ClientDirectory::kMax;
    if (i >= t_->list.bans() + t_->list.named()) return false;
    if (unseen(i, out)) return true;
  }
}

size_t DeviceStore::addresses(uint32_t ip, AddressTime (&out)[kMaxTimes]) {
  if (!t_) return 0;
  Guard g(lock_);
  const ClientEntry* e = t_->clients.find(ip);
  if (!e) return 0;
  size_t n = 0;
  out[n++] = {ip, e->sinceMs, UINT64_MAX};
  for (size_t i = 0; i < e->pastCount; i++) out[n++] = {e->past[i].ip, e->past[i].fromMs, e->past[i].untilMs};
  return n;
}

// ---- changes ------------------------------------------------------------------------------

DeviceListPtr DeviceStore::copy() {
  DeviceListPtr l = t_ ? makeDeviceList(memory_) : nullptr;
  if (l) {
    Guard g(lock_);
    *l = t_->list;
  }
  return l;
}

// Made from a copy(): what learn() did since is lost, and done again as the revision changes.
void DeviceStore::apply(const DeviceList& next) {
  Guard g(lock_);
  t_->list = next;
  listRevision_++;
}

DeviceStatus DeviceStore::save(const DeviceList& next, bool bans, util::SaveMode mode) {
  void* const buf = memory_.alloc(kTextBytes);
  if (!buf) return DeviceStatus::kNoMemory;
  char* const text = static_cast<char*>(buf);
  const size_t n = bans ? next.serializeBans(text, kTextBytes) : next.serializeNames(text, kTextBytes);
  const bool ok = file(bans).save(text, n, mode);
  memory_.release(buf);
  if (!ok) {
    log_.log(LogLevel::kError, kTag, "cannot save %s", what(bans));
    return DeviceStatus::kNotSaved;
  }
  incomplete_[bans] = false;
  return DeviceStatus::kOk;
}

// The device the owner means, as it is known now. `known`: seen since boot or in the list.
DeviceStatus DeviceStore::resolve(const DeviceKey& who, DeviceKey& out, bool& known) {
  Guard g(lock_);
  out = who;
  known = true;
  if (who.hasMac) {
    for (size_t i = 0; i < t_->clients.count(); i++) {
      const ClientEntry& e = t_->clients.at(i);
      if (!e.key.sameMac(who)) continue;
      if (e.key.shared) return DeviceStatus::kShared;
      out = e.key;
      if (!e.hasAddress()) out.ip = 0;
      return DeviceStatus::kOk;
    }
    if (t_->list.shared(who.mac)) return DeviceStatus::kShared;
  } else if (const ClientEntry* e = t_->clients.find(who.ip)) {
    out = e->key;  // without a MAC it is not taken for one that was there before
    return DeviceStatus::kOk;
  }
  const BanEntry* b = banOf(who);
  const NameEntry* n = nameOf(who);
  known = b || n;
  if (known) out = b ? b->key() : n->key();
  return DeviceStatus::kOk;
}

DeviceStatus DeviceStore::identify(const DeviceKey& who, DeviceKey& out) {
  out = who;
  bool known;
  return t_ ? resolve(who, out, known) : DeviceStatus::kNoMemory;
}

DeviceStatus DeviceStore::toggleBan(const DeviceKey& who, bool& banned) {
  if (!t_) return DeviceStatus::kNoMemory;
  DeviceKey key;
  bool known;
  DeviceStatus st = resolve(who, key, known);
  if (st != DeviceStatus::kOk) return st;
  DeviceListPtr next = copy();
  if (!next) return DeviceStatus::kNoMemory;
  {
    Guard g(lock_);
    banned = !banOf(key);  // what the owner saw and asked for
  }
  if (banFile_.loadIncomplete()) {
    st = load(true, false);
    if (st != DeviceStatus::kOk) return st;
    next = copy();
    if (!next) return DeviceStatus::kNoMemory;
    Guard g(lock_);
    if ((banOf(key) != nullptr) == banned) return DeviceStatus::kOk;
  }
  if (!banned)
    next->unban(key);
  else if (!next->addBan(key))
    return DeviceStatus::kFull;
  st = save(*next, true, util::SaveMode::kEdit);
  if (st == DeviceStatus::kOk) apply(*next);
  return st;
}

DeviceStatus DeviceStore::setName(const DeviceKey& who, const char* name, size_t len,
                                  const DeviceType* type) {
  if (!t_) return DeviceStatus::kNoMemory;
  DeviceKey key;
  bool known;
  DeviceStatus st;
  if (nameFile_.loadIncomplete() && (st = load(false, false)) != DeviceStatus::kOk) return st;
  st = resolve(who, key, known);
  if (st != DeviceStatus::kOk) return st;
  if (!known) return DeviceStatus::kUnknown;
  const DeviceListPtr next = copy();
  if (!next) return DeviceStatus::kNoMemory;
  const int i = next->nameToChange(key);
  const DeviceType keep = len && i >= 0 ? next->name(static_cast<size_t>(i)).type : DeviceType::kNone;
  if (!next->setName(key, name, len, type ? *type : keep)) return DeviceStatus::kFull;
  st = save(*next, false, util::SaveMode::kEdit);
  if (st == DeviceStatus::kOk) apply(*next);
  return st;
}

DeviceListPtr DeviceStore::complete(util::SafeFile& f, bool bans, DeviceStatus& why) {
  why = !t_ ? DeviceStatus::kNoMemory : f.loadIncomplete() ? load(bans, false) : DeviceStatus::kOk;
  if (why != DeviceStatus::kOk) return nullptr;
  DeviceListPtr l = copy();
  if (!l) why = DeviceStatus::kNoMemory;
  return l;
}

DeviceStatus DeviceStore::replace(const DeviceList& next, bool bans) {
  if (!t_) return DeviceStatus::kNoMemory;
  const DeviceListPtr all = copy();
  if (!all) return DeviceStatus::kNoMemory;
  if (bans)
    all->takeBans(next);
  else
    all->takeNames(next);
  const DeviceStatus st = save(*all, bans, util::SaveMode::kReplace);
  if (st == DeviceStatus::kOk) apply(*all);
  return st;
}

DeviceStatus DeviceStore::startAgain(bool bans, bool& readable) {
  readable = false;
  if (!t_) return DeviceStatus::kNoMemory;
  if (!file(bans).loadIncomplete()) return DeviceStatus::kNotNeeded;
  const DeviceStatus st = load(bans, false);
  if (st != DeviceStatus::kNotLoaded) {
    readable = st == DeviceStatus::kOk;
    return st;
  }
  const DeviceListPtr l = copy();
  if (!l) return DeviceStatus::kNoMemory;
  const DeviceStatus saved = save(*l, bans, util::SaveMode::kReplace);
  if (saved == DeviceStatus::kOk) apply(*l);  // learn() ties bans to MACs again
  return saved;
}

void DeviceStore::saveLearned() {
  if (!t_) return;
  const uint64_t now = clock_.monotonicMs();
  if (now < saveAtMs_) return;
  for (const bool bans : {true, false}) {
    uint32_t gen;
    {
      Guard g(lock_);
      gen = learned_[bans];
    }
    if (gen == savedLearned_[bans] || file(bans).loadIncomplete()) continue;
    const DeviceListPtr l = copy();
    const bool ok = l && save(*l, bans, util::SaveMode::kEdit) == DeviceStatus::kOk;
    if (ok) savedLearned_[bans] = gen;
    saveAtMs_ = now + (ok ? kSaveEveryMs : kRetrySaveMs);
  }
}

}  // namespace clients
