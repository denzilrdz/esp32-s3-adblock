#include "family/profiles.h"

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <new>
#include <string_view>

#include "clients/device_ties.h"
#include "dns/local_zones.h"
#include "dns/name.h"
#include "family/services.h"
#include "rules/rule_domain.h"

namespace family {

namespace ties = clients::ties;

namespace {

using std::string_view;

constexpr const char* kHeader = "profiles 1";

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
    case Status::kNotTheSame: return "this profile was changed or replaced meanwhile: reload the page";
    case Status::kBadRule: return "not a valid domain";
    case Status::kRuleInBothLists: return "the same domain can't be allowed and blocked";
    case Status::kTooManyRules: return "too many rules in this profile (at most 64, and 3 KB of text)";
    case Status::kBadBedtime: return "a bedtime needs at least one day, a start and an end";
    case Status::kTooManyBedtimes: return "a profile can have 8 bedtimes";
    case Status::kUnknownService: return "this service is unknown";
    case Status::kBadProfile: return "not a valid profile";
    case Status::kSharedDevice:
      return "several devices share this hardware address (a repeater?): use the IP address";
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

void closureText(const Closure& c, char* out, size_t cap) {
  if (!cap) return;
  out[0] = 0;
  if (c.by == Closure::By::kNothing) return;
  snprintf(out, cap, "%s%s%s%s%s%s", c.by == Closure::By::kBedtime ? "bedtime" : "paused",
           c.untilText[0] ? " until " : "", c.untilText, c.thenBedtime ? ", then bedtime" : "",
           c.backText[0] ? " until " : "", c.backText);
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

bool parseDevice(const char* text, size_t len, clients::DeviceKey& out) {
  clients::DeviceKey k;
  k.hasMac = clients::parseMac(text, len, k.mac);
  if (!k.hasMac && (!clients::parseIp(text, len, k.ip) || !clients::deviceAddress(k.ip))) return false;
  out = k;
  return true;
}

void formatDevice(const Device& d, char (&out)[clients::kMacText]) {
  if (!d.byAddress()) return clients::formatMac(d.mac, out);
  char ip[clients::kIpText];
  clients::formatIp(d.madeFor, ip);
  memcpy(out, ip, sizeof(ip));
}

int ProfileTable::entryOf(const clients::DeviceKey& k) const {
  // As the page got it: then it is that entry, whoever has the address now.
  for (size_t i = 0; i < deviceCount_ && !k.hasMac; i++)
    if (devices_[i].byAddress() && devices_[i].madeFor == k.ip) return static_cast<int>(i);
  const ties::Match m = ties::find(devices_, deviceCount_, k);
  if (m.own >= 0 || m.address < 0) return m.own;
  // One that goes by address and has another MAC stays for that device.
  return k.hasMac && devices_[m.address].hasMac ? -1 : m.address;
}

Status ProfileTable::setDevices(uint8_t id, const clients::DeviceKey* list, size_t n) {
  if (indexOf(id) < 0) return Status::kNotFound;
  bool stays[kMaxDevices] = {false};
  for (size_t k = 0; k < n; k++) {
    const int at = entryOf(list[k]);
    if (at >= 0) stays[at] = true;
  }
  for (size_t i = deviceCount_; i-- > 0;)  // the one that takes its place has been looked at
    if (devices_[i].profile == id && !stays[i]) dropDevice(i);
  for (size_t k = 0; k < n; k++) {
    const Status st = assign(id, list[k]);
    if (st != Status::kOk) return st;
  }
  return Status::kOk;
}

Status ProfileTable::assign(uint8_t profile, const clients::DeviceKey& k) {
  if (!k.hasMac && !clients::deviceAddress(k.ip)) return Status::kBadDevice;
  if (profile && indexOf(profile) < 0) return Status::kNotFound;
  const int at = entryOf(k);
  if (profile == kEveryoneId) {
    if (at >= 0) dropDevice(static_cast<size_t>(at));
    return Status::kOk;
  }
  if (at < 0) {
    if (deviceCount_ == kMaxDevices) return Status::kTooManyDevices;
    ties::tieTo(devices_[deviceCount_], k);
    devices_[deviceCount_++].profile = profile;
  } else {
    devices_[at].profile = profile;
  }
  return Status::kOk;
}

const Device* ProfileTable::match(const clients::DeviceKey& k) const {
  const int i = ties::find(devices_, deviceCount_, k).best();
  return i < 0 ? nullptr : &devices_[i];
}

bool ProfileTable::shared(const uint8_t* mac) const {
  return std::any_of(devices_, devices_ + deviceCount_,
                     [&](const Device& d) { return d.shared && d.sameMac(mac); });
}

bool ProfileTable::onlyFor(const uint8_t* mac, uint32_t ip) const {
  return std::all_of(devices_, devices_ + deviceCount_,
                     [&](const Device& d) { return !d.sameMac(mac) || d.madeFor == ip; });
}

ProfileTable::News ProfileTable::learn(const clients::DeviceKey& k, bool settled) {
  if (!k.hasMac) return News::kNone;
  const auto withMac = [&] {
    return std::count_if(devices_, devices_ + deviceCount_, [](const Device& d) { return d.hasMac; });
  };
  const auto before = withMac();
  if (!ties::learnIn(devices_, deviceCount_, k, settled)) return News::kNone;
  return withMac() > before ? News::kFound : News::kMoved;
}

bool ProfileTable::endSharing(const uint8_t* mac) {
  return ties::endSharingIn(devices_, deviceCount_, mac);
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
  l.add("%s\n", kHeader);
  for (size_t i = 0; i < count_; i++) {
    const Profile& p = profiles_[i];
    const unsigned id = p.id;
    l.add("p %u %d %u %lld %s\n", id, p.safeSearch ? 1 : 0, static_cast<unsigned>(p.youtube),
          static_cast<long long>(p.pausedUntil), p.name);
    if (p.helpPause) l.add("h %u\n", id);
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
    char tie[clients::DeviceList::kBanLine];
    ties::tieText(devices_[i], tie);
    l.add("d %u %s\n", unsigned{devices_[i].profile}, tie);
  }
  return l.size();
}

bool ProfileTable::parse(const char* text, size_t len) {
  string_view rest(text, len);
  bool header = false, all = len && text[len - 1] == '\n';
  while (!rest.empty()) {
    const size_t n = std::min(rest.find('\n'), rest.size());
    const string_view line = rest.substr(0, n);
    rest.remove_prefix(std::min(n + 1, rest.size()));
    if (!header && line == kHeader)
      header = true;
    else
      all &= parseLine(line.data(), line.size());
  }
  return header && all;
}

bool ProfileTable::parseLine(const char* text, size_t len) {
  string_view line(text, len);
  const string_view kind = word(line);
  int64_t id;
  if (kind.size() != 1 || !number(word(line), kMaxProfiles, id) || id == 0) return false;
  const int at = indexOf(static_cast<uint8_t>(id));
  if (kind == "p") {
    int64_t safe, youtube, until = kUntilEnded;
    if (at >= 0 || count_ == kMaxProfiles || !number(word(line), 1, safe) || !number(word(line), 2, youtube))
      return false;
    const string_view paused = word(line);
    if (paused != "-1" && !number(paused, INT64_MAX, until)) return false;
    Profile& p = profiles_[count_];
    if (p.setName(line.data(), line.size()) != Status::kOk || indexOf(p.name, p.nameLen) >= 0) return false;
    p.id = static_cast<uint8_t>(id);
    p.safeSearch = safe != 0;
    p.youtube = static_cast<YoutubeMode>(youtube);
    p.pausedUntil = until;
    count_++;
    return true;
  }
  if (at < 0) return false;
  Profile& p = profiles_[at];
  if (kind == "h") {
    if (!line.empty() || p.helpPause) return false;
    p.helpPause = true;
    return true;
  }
  if (kind == "s") return p.addService(line.data(), line.size()) == Status::kOk;
  if (kind == "+" || kind == "-") return p.addRule(kind == "+", line.data(), line.size()) == Status::kOk;
  if (kind == "b") {
    int64_t days, start, end;
    if (!number(word(line), 0x7F, days) || !number(word(line), kDayMinutes - 1, start) ||
        !number(line, kDayMinutes - 1, end))
      return false;
    Bedtime b;
    b.days = static_cast<uint8_t>(days);
    b.start = static_cast<uint16_t>(start);
    b.end = static_cast<uint16_t>(end);
    return p.addBedtime(b) == Status::kOk;
  }
  if (kind != "d" || deviceCount_ == kMaxDevices) return false;
  ties::Field f{line.data(), line.size()};
  Device d;
  if (!ties::parseTie(f, d) || (d.madeFor && !clients::deviceAddress(d.madeFor))) return false;
  if (std::any_of(devices_, devices_ + deviceCount_, [&](const Device& o) {
        return o.hasMac == d.hasMac && o.madeFor == d.madeFor && o.sameDevice(d);
      }))
    return false;
  d.profile = static_cast<uint8_t>(id);
  devices_[deviceCount_++] = d;
  return true;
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

bool pausedByMistake(const Profile& p, const hal::IClock& clock) {
  constexpr int64_t kLongestPause = int64_t{kMaxPauseMinutes} * 60 + 3600;  // the clock may go back a little
  return clock.wallClockSynced() && p.pausedUntil > clock.unixTime() &&
         p.pausedUntil - clock.unixTime() > kLongestPause;
}

Closed closedNow(const Profile& p, const hal::IClock& clock) {
  const bool synced = clock.wallClockSynced();
  const int64_t now = synced ? clock.unixTime() : 0;
  const auto inWords = [&](int64_t until, char (&out)[12]) {
    static constexpr const char* kDays[] = {"Sun ", "Mon ", "Tue ", "Wed ", "Thu ", "Fri ", "Sat "};
    if (!until) return;
    const util::CivilTime t = clock.localTimeAt(until);
    snprintf(out, sizeof(out), "%s%02u:%02u", until - now < 86400 ? "" : kDays[util::weekday(t)],
             static_cast<unsigned>(t.hour) % 24, static_cast<unsigned>(t.minute) % 60);
  };
  Closed c;
  c.checkAt = now + 3600;
  Closure pause, bedtime;
  pause.by = Closure::By::kPause;
  bedtime.by = Closure::By::kBedtime;
  bool paused = p.pausedUntil == kUntilEnded, closed = false;
  if (synced) {
    const BedtimeState b = bedtimeAt(p.bedtime, p.bedtimes, clock, now);
    c.checkAt = std::min(c.checkAt, b.checkAt);
    closed = b.active;
    bedtime.until = b.until;
    inWords(b.until, bedtime.untilText);
    if (p.pausedUntil > now && !pausedByMistake(p, clock)) {
      paused = true;
      pause.until = p.pausedUntil;
      inWords(pause.until, pause.untilText);
      c.checkAt = std::min(c.checkAt, pause.until);
      const BedtimeState then = bedtimeAt(p.bedtime, p.bedtimes, clock, pause.until);
      pause.thenBedtime = then.active;
      pause.backAt = then.until;
      inWords(then.until, pause.backText);
    }
  }
  const bool pauseFirst =
      paused && (!closed || !pause.until || (bedtime.until && pause.until > bedtime.until));
  if (pauseFirst || closed) static_cast<Closure&>(c) = pauseFirst ? pause : bedtime;
  if (paused && closed) c.other = pauseFirst ? bedtime : pause;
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
  // The time again, and calls over Wi-Fi: "epdg.epc.mnc001.mcc262.pub.3gppnetwork.org" is the way to
  // the phone company (3GPP TS 23.003). In a home without reception it is the only one.
  for (const string_view zone : {".pool.ntp.org", ".pub.3gppnetwork.org"})
    if (n.size() > zone.size() && n.substr(n.size() - zone.size()) == zone) return true;
  return false;
}

namespace {

// The rules and services: allow > block > service.
dns::ProfileStep judgeRules(const Profile& p, const char* name, size_t len, Trace& t) {
  using dns::ProfileStep;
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
  if (allowed) {
    t.layer = Layer::kAllow;
    return ProfileStep::kAllowed;
  }
  if (!blocked && !service) return ProfileStep::kNone;
  t.layer = blocked ? Layer::kBlock : Layer::kService;
  t.offset = blocked ? blockedAt : serviceAt;
  t.services = blocked ? 0 : walk.services();
  return ProfileStep::kBlocked;
}

}  // namespace

dns::ProfileStep judgeTarget(const Profile& p, const char* name, size_t len, Trace* trace) {
  Trace none;
  Trace& t = trace ? *trace : none;
  if (dns::isPrivateRelay(name, len)) {
    t.layer = Layer::kRelay;
    return dns::ProfileStep::kBlocked;
  }
  return p.limits() ? judgeRules(p, name, len, t) : dns::ProfileStep::kNone;
}

dns::FamilyStep judge(const Profile& p, Closed::By closed, const char* name, size_t len,
                      dns::RewriteAnswer& rewrite, Trace* trace) {
  using dns::FamilyStep;
  Trace none;
  Trace& t = trace ? *trace : none;
  if (dns::isPrivateRelay(name, len)) {
    t.layer = Layer::kRelay;
    return FamilyStep::kRefused;
  }
  if (closed != Closed::By::kNothing && !essentialName(name, len)) {
    t.layer = closed == Closed::By::kPause ? Layer::kPause : Layer::kBedtime;
    return FamilyStep::kPaused;
  }
  if (!p.limits()) return FamilyStep::kNone;
  const dns::ProfileStep rules = judgeRules(p, name, len, t);
  if (rules == dns::ProfileStep::kBlocked) return FamilyStep::kBlocked;
  const bool allowed = rules == dns::ProfileStep::kAllowed;
  // Also for an allowed name: "YouTube is fine" doesn't mean without its restricted mode.
  if (p.safeSearch && !t.skipSafeSearch && unsafeSearch(name, len)) {
    t.layer = Layer::kSafeSearch;
    t.offset = 0;
    return FamilyStep::kNoSafeSearch;
  }
  const char* const target =
      t.skipSafeSearch ? nullptr : safeSearchTarget(name, len, p.safeSearch, p.youtube);
  if (target && aliasAnswer(target, rewrite)) {
    t.layer = Layer::kSafeSearch;
    t.offset = 0;
    return allowed ? FamilyStep::kRewriteAllowed : FamilyStep::kRewrite;
  }
  return allowed ? FamilyStep::kAllowed : FamilyStep::kNone;
}

dns::FamilyStep explain(const Profile& p, const Closed& closed, const char* name, size_t len,
                        dns::RewriteAnswer& rewrite, Explained& out) {
  out.closure = closed;
  if (out.skip != Closure::By::kNothing && out.skip == closed.by) out.closure = closed.other;
  if (out.skipClosed) out.closure = Closure{};
  out.id = p.id;
  memcpy(out.profile, p.name, p.nameLen + size_t{1});
  return judge(p, out.closure.by, name, len, rewrite, &out.trace);
}

}  // namespace family
