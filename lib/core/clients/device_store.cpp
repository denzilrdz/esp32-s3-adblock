#include "clients/device_store.h"

#include <cstring>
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

bool DeviceStore::begin(IAddressChanges* changes) {
  changes_ = changes;
  void* p = memory_.alloc ? memory_.alloc(sizeof(Tables)) : nullptr;
  if (!p) {
    log_.log(LogLevel::kError, kTag, "out of memory for the devices: bans don't work");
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
  bool noMemory = false;
  const util::LoadResult r = f.load([&](const char* p, size_t n) {
    if (n > cap - text.size()) n = cap - text.size();  // no firmware writes more
    noMemory = !text.reserve(cap) || !text.append(p, n);
    return !noMemory;
  });
  const bool ok = r != util::LoadResult::kFailed;
  if (!bans) namesIncomplete_ = !ok;
  if (!ok)
    log_.log(LogLevel::kError, kTag,
             noMemory ? "out of memory reading %s" : "cannot read all of %s: some may be missing",
             what(bans));
  if (ok || boot) {
    const DeviceListPtr read = makeDeviceList(memory_), next = copy();
    if (!read || !next) {
      f.markIncomplete();
      if (!bans) namesIncomplete_ = true;
      return DeviceStatus::kNoMemory;
    }
    const size_t len = !text.size() ? 0 : ok ? text.size() : util::wholeLines(text.data(), text.size());
    const char* data = len ? text.data() : "";
    if (bans) {
      read->parseBans(data, len);
      next->takeBans(*read);
    } else {
      read->parseNames(data, len);
      next->takeNames(*read);
    }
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

// Brings an entry up to date with the list, and the list with what is known about the device.
void DeviceStore::refresh(ClientEntry& e, uint64_t nowMs) {
  DeviceKey key = e.key;
  if (!e.hasAddress()) key.ip = 0;
  if (key.hasMac && !key.shared && t_->list.shared(key.mac)) e.key.shared = key.shared = true;
  if (key.hasMac && !e.compared) {
    // A new address since the last start is a change like any other: if the one in the list asks
    // soon, there are two devices behind this MAC.
    e.compared = true;
    const int i = t_->list.match(key);
    const DeviceKey* known = i >= 0 ? &t_->list.at(static_cast<size_t>(i)).key : nullptr;
    if (known && known->hasMac && !known->shared && known->ip && key.ip && known->ip != key.ip && !e.moves) {
      e.moves = 1;
      e.previousIp = known->ip;
      e.movedMs = nowMs;
    }
  }
  const DeviceList::Changed c = t_->list.learn(key, ClientDirectory::settled(e, nowMs));
  if (c.any()) {
    learned_[0] += c.names;
    learned_[1] += c.bans;
    listRevision_++;
  }
  e.banned = t_->list.banned(key);
  e.listRevision = listRevision_;
}

bool DeviceStore::count(ClientEntry& e) {
  if (!e.banned) return false;
  e.blocked++;
  totalBlocked_++;
  return true;
}

bool DeviceStore::checkBanned(uint32_t ip) {
  if (!t_ || ClientEntry::isStandIn(ip)) return false;
  const uint64_t now = clock_.monotonicMs();
  {
    Guard g(lock_);
    ClientEntry& e = t_->clients.obtain(ip, now);
    if (!checkDue(e, now)) {
      e.lastSeenMs = now;
      if (e.listRevision != listRevision_) refresh(e, now);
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
      id = t_->clients.identify(ip, mac, false, now);
      e = id.entry;
      e->misses = 0;
    } else if (e->misses < kQuickTries) {
      e->misses++;
    }
    e->checked = true;
    e->checkedMs = now;
    e->lastSeenMs = now;
    if (e->moves && ClientDirectory::settled(*e, now)) {  // the new address is its own now
      e->moves = 0;
      e->listRevision = 0;
    }
    if (e->listRevision != listRevision_) refresh(*e, now);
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

// ---- views --------------------------------------------------------------------------------

bool DeviceStore::isBanned(uint32_t ip) {
  if (!t_) return false;
  Guard g(lock_);
  DeviceKey key;
  if (const ClientEntry* e = t_->clients.find(ip))
    key = e->key;
  else
    key.ip = ip;
  return t_->list.banned(key);
}

void DeviceStore::fill(const DeviceRecord* r, DeviceView& out) const {
  if (!r) return;
  out.banned = r->banned;
  out.type = r->type;
  memcpy(out.name, r->name, sizeof(out.name));
}

// The list entry for a device that no client entry stands for. The last known address of one that
// is elsewhere now doesn't count.
int DeviceStore::matchUnseen(const DeviceKey& who) const {
  const int i = t_->list.match(who);
  if (i < 0) return i;
  const DeviceKey& k = t_->list.at(static_cast<size_t>(i)).key;
  for (size_t c = 0; c < t_->clients.count() && !k.shared; c++)
    if (k.sameMac(t_->clients.at(c).key)) return -1;
  return i;
}

bool DeviceStore::describe(uint32_t ip, DeviceView& out) {
  out = DeviceView{};
  if (!t_ || !ip) return false;
  Guard g(lock_);
  const ClientEntry* e = t_->clients.find(ip);
  if (e) {
    out.key = e->key;
    out.seen = true;
    out.blocked = e->blocked;
    out.allowed = e->allowed;
    if (!e->hasAddress()) out.key.ip = 0;
  } else {
    out.key.ip = ip;
  }
  const int i = e ? t_->list.match(out.key) : matchUnseen(out.key);
  if (i >= 0) {
    fill(&t_->list.at(static_cast<size_t>(i)), out);
    if (!e) out.key = t_->list.at(static_cast<size_t>(i)).key;
  }
  return e || i >= 0;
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
  for (;; cursor++) {
    Guard g(lock_);  // per entry: the DNS tasks wait for it
    const size_t i = cursor - ClientDirectory::kMax;
    if (i >= t_->list.size()) return false;
    const DeviceRecord& r = t_->list.at(i);
    bool seen = false;
    out = DeviceView{};
    out.key = r.key;
    for (size_t k = 0; k < t_->clients.count() && !seen; k++) {
      const DeviceKey& c = t_->clients.at(k).key;
      const bool sameIp = r.key.ip && c.ip == r.key.ip;
      if (sameIp) out.key.ip = 0;  // another device has it now
      seen = r.key.sameMac(c) ? sameIp || !r.key.shared : sameIp && !(r.key.hasMac && c.hasMac);
    }
    if (seen) continue;
    fill(&r, out);
    cursor++;
    return true;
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
  if (!bans) namesIncomplete_ = false;
  return DeviceStatus::kOk;
}

// The device the owner means, as it is known now. `known`: seen since boot or in the list.
DeviceStatus DeviceStore::resolve(const DeviceKey& who, DeviceKey& out, bool& known) {
  Guard g(lock_);
  out = who;
  known = false;
  if (!who.hasMac) {
    if (const ClientEntry* e = t_->clients.find(who.ip)) {
      out = e->key;
      known = true;
    } else {
      const int i = matchUnseen(who);
      known = i >= 0;
      if (known) out = t_->list.at(static_cast<size_t>(i)).key;
    }
    return DeviceStatus::kOk;
  }
  for (size_t i = 0; i < t_->clients.count(); i++) {
    const ClientEntry& e = t_->clients.at(i);
    if (!e.key.sameMac(who)) continue;
    if (e.key.shared) return DeviceStatus::kShared;
    out = e.key;
    if (!e.hasAddress()) out.ip = 0;
    known = true;
    return DeviceStatus::kOk;
  }
  if (t_->list.shared(who.mac)) return DeviceStatus::kShared;
  const int i = t_->list.match(who);
  known = i >= 0;
  if (known) out = t_->list.at(static_cast<size_t>(i)).key;
  return DeviceStatus::kOk;
}

DeviceStatus DeviceStore::toggleBan(const DeviceKey& who, bool& banned) {
  if (!t_) return DeviceStatus::kNoMemory;
  DeviceKey key;
  bool known;
  DeviceStatus st = resolve(who, key, known);
  if (st != DeviceStatus::kOk) return st;
  DeviceListPtr next = copy();
  if (!next) return DeviceStatus::kNoMemory;
  banned = !next->banned(key);  // what the owner saw and asked for
  if (banFile_.loadIncomplete()) {
    st = load(true, false);
    if (st != DeviceStatus::kOk) return st;
    next = copy();
    if (!next) return DeviceStatus::kNoMemory;
    if (next->banned(key) == banned) return DeviceStatus::kOk;
  }
  if (!banned)
    next->unban(key);
  else if (!next->ban(key))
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
  const int i = next->match(key);
  const DeviceType keep = len && i >= 0 ? next->at(static_cast<size_t>(i)).type : DeviceType::kNone;
  if (!next->name(key, name, len, type ? *type : keep)) return DeviceStatus::kFull;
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

DeviceStatus DeviceStore::startAgain(bool& readable) {
  readable = false;
  if (!t_) return DeviceStatus::kNoMemory;
  if (!nameFile_.loadIncomplete()) return DeviceStatus::kNotNeeded;
  const DeviceStatus st = load(false, false);
  if (st != DeviceStatus::kNotLoaded) {
    readable = st == DeviceStatus::kOk;
    return st;
  }
  const DeviceListPtr l = copy();
  return l ? save(*l, false, util::SaveMode::kReplace) : DeviceStatus::kNoMemory;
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
