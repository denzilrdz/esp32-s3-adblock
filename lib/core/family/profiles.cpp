#include "family/profiles.h"

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <new>
#include <string_view>

#include "dns/name.h"
#include "family/services.h"
#include "rules/rule_domain.h"

namespace family {

namespace {

using std::string_view;

bool sameName(string_view a, string_view b) {
  return a.size() == b.size() && std::equal(a.begin(), a.end(), b.begin(), [](char x, char y) {
           return dns::asciiLower(static_cast<uint8_t>(x)) == dns::asciiLower(static_cast<uint8_t>(y));
         });
}

// The next word of `line`, which loses it and one space.
string_view word(string_view& line) {
  const size_t n = std::min(line.find(' '), line.size());
  const string_view w = line.substr(0, n);
  line.remove_prefix(std::min(n + 1, line.size()));
  return w;
}

bool number(string_view w, int64_t max, int64_t& out) {
  if (w.empty() || w.size() > 12) return false;
  int64_t v = 0;
  for (const char c : w) {
    if (c < '0' || c > '9') return false;
    v = v * 10 + (c - '0');
  }
  out = v;
  return v <= max;
}

// Appends to a buffer, whole lines only.
class Lines {
 public:
  Lines(char* out, size_t cap) : out_(out), cap_(cap) {}
  template <typename... Args>
  void add(const char* format, Args... args) {
    const int n = snprintf(out_ + len_, cap_ - len_, format, args...);
    if (n > 0 && static_cast<size_t>(n) < cap_ - len_) len_ += static_cast<size_t>(n);
  }
  size_t size() const { return len_; }

 private:
  char* out_;
  size_t cap_, len_ = 0;
};

}  // namespace

const char* statusMessage(Status s) {
  switch (s) {
    case Status::kOk: return "";
    case Status::kBadName: return "a profile needs a name of 1 to 32 characters";
    case Status::kNameTaken: return "there is already a profile with this name";
    case Status::kTooManyProfiles: return "there are already 8 profiles";
    case Status::kNotFound: return "this profile no longer exists";
    case Status::kBadRule: return "not a valid domain";
    case Status::kRuleInBothLists: return "the same domain can't be allowed and blocked";
    case Status::kTooManyRules: return "too many rules in this profile (at most 64, and 3 KB of text)";
    case Status::kBadBedtime: return "a bedtime needs at least one day, a start and an end";
    case Status::kTooManyBedtimes: return "a profile can have 8 bedtimes";
    case Status::kUnknownService: return "this service is unknown";
    case Status::kBadDevice: return "not a valid device address";
    case Status::kTooManyDevices: return "96 devices already have a profile";
    case Status::kBadPause: return "a pause lasts 1 minute to 7 days, or until you end it";
    case Status::kNoClock: return "the blocker doesn't know the time yet: pause until you end it, or wait";
    case Status::kNotLoaded: return "the saved profiles can't be read";
    case Status::kNotSaved: return "could not be saved, nothing was changed";
    case Status::kNoMemory: return "not enough free memory, nothing was changed";
  }
  return "?";
}

// ---- One profile

Status Profile::setName(const char* text, size_t len) {
  char next[clients::kMaxNameBytes + 1];
  size_t n = 0;
  if (!clients::parseDeviceName(text, len, next, n) || n == 0) return Status::kBadName;
  if (sameName({next, n}, kEveryone)) return Status::kNameTaken;
  memcpy(name, next, n + 1);
  nameLen = static_cast<uint8_t>(n);
  return Status::kOk;
}

bool Profile::has(const uint64_t* sorted, size_t n, uint64_t hash) {
  return std::binary_search(sorted, sorted + n, hash);
}

Status Profile::addRule(bool allow, const char* text, size_t len) {
  char domain[rules::kMaxRuleDomain + 1];
  if (!rules::normaliseRuleDomain(text, len, domain, sizeof(domain))) return Status::kBadRule;
  const size_t n = strlen(domain);
  const uint64_t hash = blocklist::hashDomain(domain, n);
  if (allow ? allows(hash) : blocks(hash)) return Status::kOk;
  if (allow ? blocks(hash) : allows(hash)) return Status::kRuleInBothLists;
  if (ruleCount_ == kMaxRules || ruleBytes_ + n + 2 > kMaxRuleText) return Status::kTooManyRules;
  ruleText_[ruleBytes_] = allow ? '+' : '-';
  ruleText_[ruleBytes_ + 1] = static_cast<char>(n);
  memcpy(ruleText_ + ruleBytes_ + 2, domain, n);
  ruleBytes_ = static_cast<uint16_t>(ruleBytes_ + n + 2);
  uint64_t* const list = allow ? allow_ : block_;
  uint64_t* const end = list + (allow ? allowCount_ : blockCount());
  uint64_t* const at = std::lower_bound(list, end, hash);
  std::copy_backward(at, end, end + 1);
  *at = hash;
  ruleCount_++;
  if (allow) allowCount_++;
  return Status::kOk;
}

Status Profile::addService(const char* service, size_t len) {
  const int s = serviceById(service, len);
  if (s < 0) return Status::kUnknownService;
  services |= 1u << s;
  return Status::kOk;
}

Status Profile::addBedtime(const Bedtime& b) {
  if (!b.valid()) return Status::kBadBedtime;
  if (bedtimes == kMaxBedtimes) return Status::kTooManyBedtimes;
  bedtime[bedtimes++] = b;
  return Status::kOk;
}

// ---- Devices

bool parseDevice(const char* text, size_t len, Device& out) {
  Device d;
  d.hasMac = clients::parseMac(text, len, d.mac);
  if (!d.hasMac && (!clients::parseIp(text, len, d.ip) || d.ip == 0)) return false;
  d.profile = out.profile;
  out = d;
  return true;
}

void formatDevice(const Device& d, char (&out)[clients::kMacText]) {
  if (d.hasMac) return clients::formatMac(d.mac, out);
  char ip[clients::kIpText];
  clients::formatIp(d.ip, ip);
  memcpy(out, ip, sizeof(ip));
}

size_t ProfileTable::find(const Device& d) const {
  size_t i = 0;
  while (i < deviceCount_ && !(devices_[i].hasMac == d.hasMac &&
                               (d.hasMac ? !memcmp(devices_[i].mac, d.mac, 6) : devices_[i].ip == d.ip)))
    i++;
  return i;
}

Status ProfileTable::setDevices(uint8_t id, const Device* list, size_t n) {
  if (indexOf(id) < 0) return Status::kNotFound;
  for (size_t i = deviceCount_; i-- > 0;) {
    if (devices_[i].profile != id) continue;
    bool stays = false;
    for (size_t k = 0; k < n && !stays; k++) stays = find(list[k]) == i;
    if (!stays) dropDevice(i);
  }
  for (size_t k = 0; k < n; k++) {
    Device d = list[k];
    d.profile = id;
    const Status st = assign(d);
    if (st != Status::kOk) return st;
  }
  return Status::kOk;
}

Status ProfileTable::assign(const Device& d) {
  if (!d.hasMac && !d.ip) return Status::kBadDevice;
  if (d.profile && indexOf(d.profile) < 0) return Status::kNotFound;
  const size_t at = find(d);
  if (d.profile == kEveryoneId) {
    if (at < deviceCount_) dropDevice(at);
    return Status::kOk;
  }
  if (at == deviceCount_) {
    if (deviceCount_ == kMaxDevices) return Status::kTooManyDevices;
    deviceCount_++;
    devices_[at] = d;
  }
  devices_[at].profile = d.profile;
  if (d.ip) devices_[at].ip = d.ip;
  return Status::kOk;
}

uint8_t ProfileTable::profileOf(const uint8_t* mac, uint32_t ip) const {
  uint8_t byAddress = kEveryoneId;
  for (size_t i = 0; i < deviceCount_; i++) {
    const Device& d = devices_[i];
    if (d.hasMac && mac) {
      if (!memcmp(d.mac, mac, 6)) return d.profile;
    } else if (ip && d.ip == ip && (!d.hasMac || !byAddress)) {
      byAddress = d.profile;
    }
  }
  return byAddress;
}

bool ProfileTable::learn(const uint8_t* mac, uint32_t ip) {
  if (!ip) return false;
  Device* known = nullptr;
  size_t plain = deviceCount_;
  bool changed = false;
  for (size_t i = 0; i < deviceCount_; i++) {
    Device& d = devices_[i];
    if (d.hasMac && !memcmp(d.mac, mac, 6)) {
      known = &d;
    } else if (d.ip == ip && d.hasMac) {
      d.ip = 0;  // another device has this address now
      changed = true;
    } else if (d.ip == ip) {
      plain = i;
    }
  }
  if (known && known->ip != ip) {
    known->ip = ip;
    changed = true;
  }
  if (plain == deviceCount_) return changed;
  if (known) {  // the owner chose for this MAC: the entry for its address is an older choice
    dropDevice(plain);
  } else {
    memcpy(devices_[plain].mac, mac, 6);
    devices_[plain].hasMac = true;
  }
  return true;
}

// ---- The table

int ProfileTable::indexOf(uint8_t id) const {
  for (size_t i = 0; i < count_; i++)
    if (profiles_[i].id == id) return static_cast<int>(i);
  return -1;
}

int ProfileTable::indexOf(const char* name, size_t len) const {
  for (size_t i = 0; i < count_; i++)
    if (sameName({profiles_[i].name, profiles_[i].nameLen}, {name, len})) return static_cast<int>(i);
  return -1;
}

Status ProfileTable::put(const Profile& p, uint8_t& id) {
  if (!p.nameLen) return Status::kBadName;
  int at = -1;
  if (p.id) {
    at = indexOf(p.id);
    if (at < 0) return Status::kNotFound;
  }
  const int same = indexOf(p.name, p.nameLen);
  if (same >= 0 && same != at) return Status::kNameTaken;
  uint8_t next = p.id;
  if (at < 0) {
    if (count_ == kMaxProfiles) return Status::kTooManyProfiles;
    next = 1;
    while (indexOf(next) >= 0) next++;
    at = count_++;
  }
  profiles_[at] = p;
  profiles_[at].id = id = next;
  return Status::kOk;
}

Status ProfileTable::remove(uint8_t id, size_t& devices) {
  devices = 0;
  const int at = indexOf(id);
  if (at < 0) return Status::kNotFound;
  for (size_t i = deviceCount_; i-- > 0;)
    if (devices_[i].profile == id) {
      dropDevice(i);
      devices++;
    }
  std::copy(profiles_ + at + 1, profiles_ + count_, profiles_ + at);
  count_--;
  return Status::kOk;
}

size_t ProfileTable::serialize(char* out, size_t cap) const {
  Lines l(out, cap);
  l.add("%s\n", "profiles 1");
  for (size_t i = 0; i < count_; i++) {
    const Profile& p = profiles_[i];
    const unsigned id = p.id;
    l.add("p %u %d %u %lld %s\n", id, p.safeSearch ? 1 : 0, static_cast<unsigned>(p.youtube),
          static_cast<long long>(p.pausedUntil), p.name);
    for (size_t s = 0; s < kServiceCount; s++)
      if (p.services & (1u << s)) l.add("s %u %s\n", id, serviceId(s));
    for (size_t b = 0; b < p.bedtimes; b++)
      l.add("b %u %u %u %u\n", id, unsigned{p.bedtime[b].days}, unsigned{p.bedtime[b].start},
            unsigned{p.bedtime[b].end});
    p.forEachRule([&](bool allow, const char* name, size_t n) {
      l.add("%c %u %.*s\n", allow ? '+' : '-', id, static_cast<int>(n), name);
    });
  }
  for (size_t i = 0; i < deviceCount_; i++) {
    const Device& d = devices_[i];
    char mac[clients::kMacText] = "-", ip[clients::kIpText] = "-";
    if (d.hasMac) clients::formatMac(d.mac, mac);
    if (d.ip) clients::formatIp(d.ip, ip);
    l.add("d %u %s %s\n", unsigned{d.profile}, mac, ip);
  }
  return l.size();
}

void ProfileTable::parse(const char* text, size_t len) {
  string_view rest(text, len);
  while (!rest.empty()) {
    const size_t n = std::min(rest.find('\n'), rest.size());
    string_view line = rest.substr(0, n);
    rest.remove_prefix(std::min(n + 1, rest.size()));
    const string_view kind = word(line);
    int64_t id;
    if (kind.size() != 1 || !number(word(line), kMaxProfiles, id) || id == 0) continue;
    const int at = indexOf(static_cast<uint8_t>(id));
    if (kind == "p") {
      int64_t safe, youtube, until = kUntilEnded;
      if (at >= 0 || count_ == kMaxProfiles || !number(word(line), 1, safe) ||
          !number(word(line), 2, youtube))
        continue;
      const string_view paused = word(line);
      if (paused != "-1" && !number(paused, INT64_MAX, until)) continue;
      Profile& p = profiles_[count_];
      if (p.setName(line.data(), line.size()) != Status::kOk || indexOf(p.name, p.nameLen) >= 0) continue;
      p.id = static_cast<uint8_t>(id);
      p.safeSearch = safe != 0;
      p.youtube = static_cast<YoutubeMode>(youtube);
      p.pausedUntil = until;
      count_++;
      continue;
    }
    if (at < 0) continue;
    Profile& p = profiles_[at];
    if (kind == "s") {
      (void)p.addService(line.data(), line.size());
    } else if (kind == "+" || kind == "-") {
      (void)p.addRule(kind == "+", line.data(), line.size());
    } else if (kind == "b") {
      int64_t days, start, end;
      if (!number(word(line), 0x7F, days) || !number(word(line), kDayMinutes - 1, start) ||
          !number(line, kDayMinutes - 1, end))
        continue;
      Bedtime b;
      b.days = static_cast<uint8_t>(days);
      b.start = static_cast<uint16_t>(start);
      b.end = static_cast<uint16_t>(end);
      (void)p.addBedtime(b);
    } else if (kind == "d") {
      Device d;
      const string_view mac = word(line);
      d.hasMac = clients::parseMac(mac.data(), mac.size(), d.mac);
      if ((!d.hasMac && mac != "-") || (!clients::parseIp(line.data(), line.size(), d.ip) && line != "-"))
        continue;
      d.profile = static_cast<uint8_t>(id);
      (void)assign(d);
    }
  }
}

ProfileTablePtr makeProfileTable(util::Memory memory, const ProfileTable* copyOf) {
  void* const p = memory.alloc ? memory.alloc(sizeof(ProfileTable)) : nullptr;
  if (!p) return nullptr;
  ProfileTable* const t = copyOf ? new (p) ProfileTable(*copyOf) : new (p) ProfileTable();
  return ProfileTablePtr(t, [release = memory.release](ProfileTable* x) {
    x->~ProfileTable();
    release(x);
  });
}

// ---- Decisions

Closed closedNow(const Profile& p, const hal::IClock& clock) {
  const bool synced = clock.wallClockSynced();
  const int64_t now = synced ? clock.unixTime() : 0;
  const auto closure = [&](Closure::By by, int64_t until) {
    static constexpr const char* kDays[] = {"Sun ", "Mon ", "Tue ", "Wed ", "Thu ", "Fri ", "Sat "};
    Closure c;
    c.by = by;
    c.until = until;
    if (!until) return c;
    const util::CivilTime t = clock.localTimeAt(until);
    snprintf(c.untilText, sizeof(c.untilText), "%s%02u:%02u",
             until - now < 86400 ? "" : kDays[util::weekday(t)], static_cast<unsigned>(t.hour) % 24,
             static_cast<unsigned>(t.minute) % 60);
    return c;
  };
  Closed c;
  c.checkAt = now + 3600;
  Closure pause, bedtime;
  if (p.pausedUntil == kUntilEnded) {
    pause = closure(Closure::By::kPause, 0);
  } else if (synced && p.pausedUntil > now) {
    pause = closure(Closure::By::kPause, p.pausedUntil);
    c.checkAt = std::min(c.checkAt, p.pausedUntil);
  }
  if (synced) {
    const BedtimeState b = bedtimeAt(p.bedtime, p.bedtimes, clock, now);
    c.checkAt = std::min(c.checkAt, b.checkAt);
    if (b.active) bedtime = closure(Closure::By::kBedtime, b.until);
  }
  const bool pauseFirst =
      bedtime.by == Closure::By::kNothing ||
      (pause.by != Closure::By::kNothing && (!pause.until || (bedtime.until && pause.until > bedtime.until)));
  static_cast<Closure&>(c) = pauseFirst ? pause : bedtime;
  c.other = pauseFirst ? bedtime : pause;
  return c;
}

bool essentialName(const char* name, size_t len) {
  static constexpr string_view kExact[] = {
      // "Is there internet?"
      "captive.apple.com", "connectivitycheck.gstatic.com", "connectivitycheck.android.com",
      "www.msftconnecttest.com", "ipv6.msftconnecttest.com", "www.msftncsi.com", "dns.msftncsi.com",
      "detectportal.firefox.com", "connectivity-check.ubuntu.com", "nmcheck.gnome.org",
      // The time.
      "time.apple.com", "time-ios.apple.com", "time-macos.apple.com", "time.windows.com", "time.google.com",
      "time.android.com", "time.cloudflare.com", "time.nist.gov", "ntp.ubuntu.com", "pool.ntp.org"};
  const string_view n(name, len);
  for (const string_view e : kExact)
    if (n == e) return true;
  constexpr string_view kPool = ".pool.ntp.org";
  return n.size() > kPool.size() && n.substr(n.size() - kPool.size()) == kPool;
}

dns::FamilyStep judge(const Profile& p, Closed::By closed, const char* name, size_t len,
                      dns::RewriteAnswer& rewrite, Trace* trace) {
  using dns::FamilyStep;
  Trace none;
  Trace& t = trace ? *trace : none;
  if (closed != Closed::By::kNothing && !essentialName(name, len)) {
    t.layer = closed == Closed::By::kPause ? Layer::kPause : Layer::kBedtime;
    return FamilyStep::kPaused;
  }
  if (!p.limits()) return FamilyStep::kNone;
  ServiceWalk walk(t.skipServices ? 0 : p.services);
  bool blocked = false, service = false;
  size_t blockedAt = 0, serviceAt = 0;
  const bool allowed = blocklist::forEachCandidate(name, len, [&](uint64_t hash, size_t offset) {
    if (offset != t.skipAllow && p.allows(hash)) {
      t.offset = offset;
      return true;
    }
    if (!blocked && offset != t.skipBlock && p.blocks(hash)) {
      blocked = true;
      blockedAt = offset;
    }
    if (!service && walk.see(hash)) {
      service = true;
      serviceAt = offset;
    }
    return false;
  });
  if (!allowed && (blocked || service)) {
    t.layer = blocked ? Layer::kBlock : Layer::kService;
    t.offset = blocked ? blockedAt : serviceAt;
    t.services = blocked ? 0 : walk.services();
    return FamilyStep::kBlocked;
  }
  // Also for an allowed name: "YouTube is fine" doesn't mean without its restricted mode.
  const char* const target =
      t.skipSafeSearch ? nullptr : safeSearchTarget(name, len, p.safeSearch, p.youtube);
  if (target && aliasAnswer(target, rewrite)) {
    t.layer = Layer::kSafeSearch;
    t.offset = 0;
    return FamilyStep::kRewrite;
  }
  if (!allowed) return FamilyStep::kNone;
  t.layer = Layer::kAllow;
  return FamilyStep::kAllowed;
}

dns::FamilyStep explain(const Profile& p, const Closed& closed, const char* name, size_t len,
                        dns::RewriteAnswer& rewrite, Explained& out) {
  out.closure = closed;
  if (out.skip != Closure::By::kNothing && out.skip == closed.by) out.closure = closed.other;
  out.id = p.id;
  memcpy(out.profile, p.name, p.nameLen + size_t{1});
  return judge(p, out.closure.by, name, len, rewrite, &out.trace);
}

}  // namespace family
