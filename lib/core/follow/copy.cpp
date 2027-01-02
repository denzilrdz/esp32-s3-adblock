#include "follow/copy.h"

#include <cstring>
#include <initializer_list>

#include "util/sha256.h"

namespace follow {

namespace {

const char* const kCopied[] = {"up_pri",    "up_sec",   "up_doh", "up_plain", "up_cip",     "up_cip2",
                               "up_cname",  "up_cdoh",  "pad",    "ad",       "blk_ttl",    "icloud",
                               "ff_canary", "priv_rev", "tz",     "rb_mode",  "rb_day",     "rb_time",
                               "qlog",      "help",     "cname",  "rebind",   "find_names", "stale"};
const char* const kOwn[] = {"log", "btn_pause", "led", "led_pin",
                            "cpu_mhz"};  // about this one board and where it stands
// Those of kCopied that firmware 1.0.0 doesn't know.
const char* const kLater[] = {"stale"};

constexpr int kDay = 24 * 60;
constexpr int kListMinutes = 20;    // up to 10 of jitter, the download, loading
constexpr int kRebootMinutes = 60;  // sched::RebootScheduler::kWindowMinutes

// [a, a + aLen) and [b, b + bLen) on a clock.
bool apart(int a, int aLen, int b, int bLen) {
  const int d = ((b - a) % kDay + kDay) % kDay;
  return d >= aLen && d <= kDay - bLen;
}

bool sameList(const rules::RuleListPtr& a, const rules::RuleListPtr& b) {
  if (!b) return false;
  const size_t n = a ? a->bytes() : 0;
  return n == b->bytes() && (n == 0 || memcmp(a->text(), b->text(), n) == 0);
}

// Is `own` the entry that `in` stands for? One that has learned less than `in` isn't.
bool sameTie(const clients::DeviceTie& in, const clients::DeviceTie& own) {
  const uint32_t inFor = in.madeFor ? in.madeFor : in.lastIp, ownFor = own.madeFor ? own.madeFor : own.lastIp;
  if (!in.hasMac) return inFor == ownFor;
  if (!own.hasMac || memcmp(in.mac, own.mac, sizeof(in.mac)) != 0) return false;
  return !(in.shared || own.shared) || !inFor || inFor == ownFor;
}

bool sameBans(const clients::DeviceListPtr& in, const clients::DeviceListPtr& own) {
  if (!own) return false;
  const size_t n = in ? in->bans() : 0;
  if (n != own->bans()) return false;
  for (size_t i = 0; i < n; i++) {
    bool found = false;
    for (size_t k = 0; k < n && !found; k++) found = sameTie(in->ban(i), own->ban(k));
    if (!found) return false;
  }
  return true;
}

bool sameNames(const clients::DeviceListPtr& in, const clients::DeviceListPtr& own) {
  if (!own) return false;
  const size_t n = in ? in->named() : 0;
  if (n != own->named()) return false;
  for (size_t i = 0; i < n; i++) {
    const clients::NameEntry& a = in->name(i);
    bool found = false;
    for (size_t k = 0; k < n && !found; k++) {
      const clients::NameEntry& b = own->name(k);
      found = a.type == b.type && strcmp(a.name, b.name) == 0 && sameTie(a, b);
    }
    if (!found) return false;
  }
  return true;
}

bool sameRewrites(const rules::RewriteTablePtr& in, const rules::RewriteTablePtr& own) {
  if (!own) return false;
  const size_t n = in ? in->size() : 0;
  if (n != own->size()) return false;
  rules::RewriteView a, b;
  for (size_t i = 0; i < n; i++) {
    if (!in->view(i, 0, a)) return false;
    bool found = false;
    for (size_t k = 0; k < n && !found; k++)
      found = own->view(k, 0, b) && strcmp(a.domain, b.domain) == 0 && strcmp(a.target, b.target) == 0;
    if (!found) return false;
  }
  return true;
}

// Everything that the owner chose, but for the devices. Allowed names first: a settings file keeps
// the order within each list only.
void digest(const family::Profile& p, uint8_t (&out)[util::kSha256Size]) {
  util::Sha256 h;
  const auto add = [&h](uint32_t v) {
    const uint8_t b[4] = {static_cast<uint8_t>(v), static_cast<uint8_t>(v >> 8),
                          static_cast<uint8_t>(v >> 16), static_cast<uint8_t>(v >> 24)};
    h.update(b, sizeof(b));
  };
  const auto text = [&](const char* s, size_t n) {
    add(static_cast<uint32_t>(n));
    h.update(reinterpret_cast<const uint8_t*>(s), n);
  };
  text(p.name, p.nameLen);
  add(p.safeSearch);
  add(static_cast<uint32_t>(p.youtube));
  add(p.services);
  add(p.helpPause);
  add(p.bedtimes);
  for (size_t i = 0; i < p.bedtimes; i++) {
    add(p.bedtime[i].days);
    add(p.bedtime[i].start);
    add(p.bedtime[i].end);
  }
  for (const bool allow : {true, false}) {
    add(allow);
    p.forEachRule([&](bool a, const char* name, size_t n) {
      if (a == allow) text(name, n);
    });
  }
  h.finish(out);
}

bool sameProfiles(const family::ProfileTablePtr& in, const family::ProfileTablePtr& own) {
  if (!own) return false;
  if (!in) return own->size() == 0;
  if (in->size() != own->size() || in->devices() != own->devices()) return false;
  for (size_t i = 0; i < in->size(); i++) {
    uint8_t a[util::kSha256Size], b[util::kSha256Size];
    digest(in->at(i), a);
    digest(own->at(i), b);
    if (memcmp(a, b, sizeof(a)) != 0) return false;
  }
  for (size_t i = 0; i < in->devices(); i++) {
    const family::Device& a = in->device(i);
    bool found = false;
    for (size_t k = 0; k < own->devices() && !found; k++) {
      const family::Device& b = own->device(k);
      found = in->indexOf(a.profile) == own->indexOf(b.profile) && sameTie(a, b);
    }
    if (!found) return false;
  }
  return true;
}

}  // namespace

bool copiedSetting(const char* key) {
  for (const char* k : kCopied)
    if (!strcmp(k, key)) return true;
  return false;
}

bool knownSetting(const char* key) {
  for (const char* k : kOwn)
    if (!strcmp(k, key)) return true;
  return copiedSetting(key);
}

bool sentSetting(const char* key, const char* value) {
  if (!copiedSetting(key)) return false;
  char text[128];
  for (const char* k : kLater)
    if (!strcmp(k, key))
      return !config::fieldText(config::AppConfig{}, k, text, sizeof(text)) || strcmp(text, value) != 0;
  return true;
}

void laterToDefaults(config::AppConfig& c) {
  char text[128];
  for (const char* k : kLater)
    if (config::fieldText(config::AppConfig{}, k, text, sizeof(text))) config::setField(c, k, text);
}

bool nothingIn(const config::Backup& b) {
  return b.blockRules && !b.blockRules->count() && b.allowRules && !b.allowRules->count() && b.bans &&
         !b.bans->bans() && b.names && !b.names->named() && b.rewrites && !b.rewrites->size() && b.profiles &&
         !b.profiles->size();
}

uint32_t shiftMinutes(uint32_t listMinute, uint32_t rebootMinute, bool reboots) {
  const int list = static_cast<int>(listMinute), reboot = static_cast<int>(rebootMinute);
  // 60 apart, and each of the two conditions rules out 80 minutes: one of five always fits.
  // An odd half hour, because a failed download is tried again every hour.
  for (int s = 90; s < 390; s += 60)
    if (!reboots || (apart(list + s, kListMinutes, reboot, kRebootMinutes) &&
                     apart(list, kListMinutes, reboot + s, kRebootMinutes)))
      return static_cast<uint32_t>(s);
  return 90;
}

void adapt(config::Backup& in, const config::AppConfig& own) {
  config::AppConfig next = own;
  char text[128];
  for (const char* k : kCopied)
    if (config::fieldText(in.settings, k, text, sizeof(text))) config::setField(next, k, text);

  const uint32_t list = in.blocklistHour * 60u + in.blocklistMinute;
  sched::RebootPlan& r = next.reboot;
  const uint32_t reboot = r.hour * 60u + r.minute;
  const uint32_t shift = shiftMinutes(list, reboot, r.mode != sched::RebootMode::kOff);
  const uint32_t newList = (list + shift) % kDay, newReboot = (reboot + shift) % kDay;
  in.blocklistHour = static_cast<uint8_t>(newList / 60);
  in.blocklistMinute = static_cast<uint8_t>(newList % 60);
  if (reboot + shift >= static_cast<uint32_t>(kDay)) r.weekday = static_cast<uint8_t>((r.weekday + 1) % 7);
  r.hour = static_cast<uint8_t>(newReboot / 60);
  r.minute = static_cast<uint8_t>(newReboot % 60);
  in.settings = next;
}

bool sameCopied(const config::AppConfig& a, const config::AppConfig& b) {
  char x[128], y[128];
  for (const char* k : kCopied) {
    if (!config::fieldText(a, k, x, sizeof(x)) || !config::fieldText(b, k, y, sizeof(y))) return false;
    if (strcmp(x, y) != 0) return false;
  }
  return true;
}

uint32_t differences(const config::Backup& in, const config::Backup& own) {
  uint32_t d = 0;
  if (!sameCopied(in.settings, own.settings)) d |= partBit(Part::kSettings);
  if (in.blocklistUrl != own.blocklistUrl) d |= partBit(Part::kListUrl);
  if (in.blocklistHour != own.blocklistHour || in.blocklistMinute != own.blocklistMinute)
    d |= partBit(Part::kListTime);
  if (!sameList(in.blockRules, own.blockRules) || !sameList(in.allowRules, own.allowRules))
    d |= partBit(Part::kRules);
  if (!sameBans(in.bans, own.bans)) d |= partBit(Part::kBans);
  if (!sameNames(in.names, own.names)) d |= partBit(Part::kNames);
  if (!sameRewrites(in.rewrites, own.rewrites)) d |= partBit(Part::kRewrites);
  if (!sameProfiles(in.profiles, own.profiles)) d |= partBit(Part::kProfiles);
  return d;
}

}  // namespace follow
