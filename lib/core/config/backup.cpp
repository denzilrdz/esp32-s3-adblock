#include "config/backup.h"

#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <new>
#include <utility>

#include "family/profile_json.h"
#include "rules/rule_domain.h"
#include "util/civil_time.h"
#include "util/json.h"

namespace config {

namespace {

enum class Kind { kText, kBool, kNumber };

Kind kindOf(const char* key) {
  static const char* const bools[] = {"up_doh",    "up_plain", "up_cdoh",    "pad",  "ad",
                                      "ff_canary", "icloud",   "priv_rev",   "help", "btn_pause",
                                      "cname",     "rebind",   "find_names", "stale"};
  static const char* const numbers[] = {"blk_ttl", "log", "rb_day", "led_pin", "cpu_mhz"};
  for (const char* k : bools)
    if (!strcmp(k, key)) return Kind::kBool;
  for (const char* k : numbers)
    if (!strcmp(k, key)) return Kind::kNumber;
  return Kind::kText;
}

bool isKey(const char* key) {
  for (size_t i = 0; i < kKeyCount; i++)
    if (!strcmp(kKeys[i], key)) return true;
  return false;
}

void hhmm(char (&out)[6], uint8_t h, uint8_t m) {
  snprintf(out, sizeof(out), "%02u:%02u", h % 24u, m % 60u);
}

void writeRules(util::JsonWriter& w, const rules::RuleListPtr& list, bool patterns) {
  w.beginArray();
  if (list)
    for (const rules::Rule r : *list)
      if (rules::isPattern(r.text, r.len) == patterns) w.value(r.text, r.len);
  w.endArray();
}

void writeIp(util::JsonWriter& w, uint32_t address) {
  char ip[clients::kIpText];
  clients::formatIp(address, ip);
  w.value(ip);
}

void writeTie(util::JsonWriter& w, const clients::DeviceTie& t) {
  if (t.hasMac) {
    char mac[clients::kMacText];
    clients::formatMac(t.mac, mac);
    w.key("mac");
    w.value(mac);
  }
  if (t.lastIp) {
    w.key("ip");
    writeIp(w, t.lastIp);
  }
  if (t.madeFor && t.madeFor != t.lastIp) {
    w.key("madeFor");
    writeIp(w, t.madeFor);
  }
  if (t.shared) {
    w.key("shared");
    w.value(true);
  }
}

class Parser {
 public:
  Parser(const char* text, size_t len, char* why, size_t cap, util::Memory memory)
      : r_(text, len), why_(why), cap_(cap), memory_(memory) {}

  bool noMemory() const { return noMemory_; }

  bool run(const AppConfig& current, Backup& b) {
    b = Backup{};
    b.settings = current;
    if (!r_.beginObject()) return say("not a settings file (expected a JSON object)");
    bool sawFormat = false, sawVersion = false;
    char key[32];
    static const char* const kSections[] = {"format",   "version",   "settings", "blocklist", "rules",
                                            "bans",     "bansByMac", "devices",  "rewrites",  "profiles",
                                            "firmware", "hostname",  "exported"};
    uint32_t sections = 0;
    while (r_.nextKey(key, sizeof(key))) {
      bool ok;
      ctx_ = key;
      if (isTwice(kSections, sections, key)) return say("\"%s\" is in the file twice", key);
      if (!strcmp(key, "format")) {
        char f[48];
        if (r_.peek() != util::JsonReader::Type::kString || !r_.readString(f, sizeof(f)) ||
            strcmp(f, kBackupFormat) != 0)
          return say("not a settings file from this ad blocker");
        ok = sawFormat = true;
      } else if (!strcmp(key, "version")) {
        uint32_t v = 0;
        ok = r_.readU32(v);
        if (ok && (v < 1 || v > kBackupVersion))
          return say("settings file version %lu needs newer firmware", static_cast<unsigned long>(v));
        sawVersion = true;
      } else if (!strcmp(key, "settings")) {
        ok = settings(b);
      } else if (!strcmp(key, "blocklist")) {
        ok = blocklist(b);
      } else if (!strcmp(key, "rules")) {
        ok = rules(b);
      } else if (!strcmp(key, "bans")) {
        ok = bans(b);
      } else if (!strcmp(key, "bansByMac")) {
        ok = bansByMac(b);
      } else if (!strcmp(key, "devices")) {
        ok = devices(b);
      } else if (!strcmp(key, "rewrites")) {
        ok = rewrites(b);
      } else if (!strcmp(key, "profiles")) {
        ok = profiles(b);
      } else if (!strcmp(key, "firmware") || !strcmp(key, "hostname") || !strcmp(key, "exported")) {
        ok = r_.skipValue();  // informational only
      } else {
        b.ignoredKeys++;
        ok = r_.skipValue();
      }
      if (!ok) return failed();
    }
    ctx_ = nullptr;
    if (!r_.ok() || !r_.atEnd()) return failed();
    if (!sawFormat) return say("not a settings file from this ad blocker (no \"format\")");
    if (!sawVersion) return say("settings file has no \"version\"");
    if (b.bans && !added(b.bans->finishBans())) return false;
    if (b.hasSettings) {
      const char* why = nullptr;
      if (!validate(b.settings, &why)) return say("settings: %s", why);
    }
    return true;
  }

 private:
  __attribute__((format(printf, 2, 3))) bool say(const char* fmt, ...) {
    if (!message_) {
      va_list ap;
      va_start(ap, fmt);
      vsnprintf(why_, cap_, fmt, ap);
      va_end(ap);
      message_ = true;
    }
    return false;
  }
  // The dashboard names the list address before it sends the file. It reads that with JSON.parse, where
  // the last of two keys wins: a second "blocklist" would make it name another address than the one set
  // here. `seen` belongs to one object. Unknown keys don't matter.
  template <size_t N>
  static bool isTwice(const char* const (&known)[N], uint32_t& seen, const char* key) {
    static_assert(N <= 32, "one bit each");
    for (size_t i = 0; i < N; i++) {
      if (strcmp(known[i], key) != 0) continue;
      const uint32_t bit = 1u << i;
      const bool twice = seen & bit;
      seen |= bit;
      return twice;
    }
    return false;
  }
  // A reader error, with the section it happened in.
  bool failed() {
    if (message_) return false;
    const unsigned long at = static_cast<unsigned long>(r_.errorOffset());
    return ctx_ ? say("%s: %s (byte %lu)", ctx_, r_.error(), at)
                : say("not valid JSON: %s (byte %lu)", r_.error(), at);
  }

  bool settings(Backup& b) {
    if (!r_.beginObject()) return false;
    b.hasSettings = true;
    char key[24], text[128];
    while (r_.nextKey(key, sizeof(key))) {
      const Kind kind = kindOf(key);
      const util::JsonReader::Type t = r_.peek();
      bool ok = true;
      if (!isKey(key)) {
        b.ignoredKeys++;
        if (!r_.skipValue()) return false;
        continue;
      }
      if (t == util::JsonReader::Type::kString) {
        ok = r_.readString(text, sizeof(text));
      } else if (t == util::JsonReader::Type::kBool && kind == Kind::kBool) {
        bool v = false;
        ok = r_.readBool(v);
        snprintf(text, sizeof(text), "%d", v ? 1 : 0);
      } else if (t == util::JsonReader::Type::kNumber && kind == Kind::kNumber) {
        uint32_t v = 0;
        ok = r_.readU32(v);
        snprintf(text, sizeof(text), "%lu", static_cast<unsigned long>(v));
      } else if (t == util::JsonReader::Type::kNone) {
        return r_.skipValue();  // reports the syntax error
      } else {
        return say("settings.%s: wrong type of value", key);
      }
      if (!ok) return false;
      if (setField(b.settings, key, text) != SetResult::kOk)
        return say("settings.%s: invalid value \"%s\"", key, text);
    }
    return r_.ok();
  }

  bool blocklist(Backup& b) {
    if (!r_.beginObject()) return false;
    char key[16];
    static const char* const kFields[] = {"url", "time"};
    uint32_t seen = 0;
    while (r_.nextKey(key, sizeof(key))) {
      if (isTwice(kFields, seen, key)) return say("\"blocklist.%s\" is in the file twice", key);
      if (!strcmp(key, "url")) {
        char url[kMaxBlocklistUrl + 1];
        size_t n = 0;
        if (!r_.readString(url, sizeof(url), &n)) return false;
        const char* bad = nullptr;
        if (!validBlocklistUrl(url, n, &bad)) return say("%s", bad);
        b.blocklistUrl.assign(url, n);
        b.hasBlocklistUrl = true;
      } else if (!strcmp(key, "time")) {
        char t[8];
        if (r_.peek() != util::JsonReader::Type::kString || !r_.readString(t, sizeof(t)))
          return say("blocklist.time must be HH:MM");
        if (!util::parseHhMm(t, b.blocklistHour, b.blocklistMinute))
          return say("blocklist.time must be HH:MM");
        b.hasBlocklistTime = true;
      } else {
        b.ignoredKeys++;
        if (!r_.skipValue()) return false;
      }
    }
    return r_.ok();
  }

  bool ruleList(const char* name, bool patterns, rules::RuleListPtr& out) {
    if (!r_.beginArray()) return false;
    auto list = std::make_shared<rules::RuleList>(memory_);
    const size_t max = patterns ? rules::kMaxPatterns : kMaxBackupRules;
    rules::UniqueRules unique(*list, max);  // the dashboard never stores one twice
    char raw[300], norm[rules::kMaxRuleDomain + 1];
    while (r_.nextElement()) {
      size_t n = 0;
      if (!r_.readString(raw, sizeof(raw), &n)) return false;
      if (!rules::normaliseRule(raw, n, norm, sizeof(norm)) ||
          rules::isPattern(norm, strlen(norm)) != patterns)
        return say("rules.%s: invalid %s \"%.60s\"", name, patterns ? "pattern" : "domain", raw);
      switch (unique.add({norm, strlen(norm)})) {
        case rules::UniqueRules::Added::kAdded:
        case rules::UniqueRules::Added::kDuplicate: break;
        case rules::UniqueRules::Added::kFull:
          return say("rules.%s: more than %u %s", name, static_cast<unsigned>(max),
                     patterns ? "patterns" : "domains");
        case rules::UniqueRules::Added::kNoMemory:
          noMemory_ = true;
          return say("not enough free memory for the rules");
      }
    }
    list->trim();
    out = std::move(list);
    return r_.ok();
  }

  bool rules(Backup& b) {
    if (!r_.beginObject()) return false;
    char key[16];
    rules::RuleListPtr blockPatterns, allowPatterns;
    while (r_.nextKey(key, sizeof(key))) {
      if (!strcmp(key, "block")) {
        ctx_ = "rules.block";
        b.hasBlockRules = true;
        if (!ruleList("block", false, b.blockRules)) return false;
      } else if (!strcmp(key, "allow")) {
        ctx_ = "rules.allow";
        b.hasAllowRules = true;
        if (!ruleList("allow", false, b.allowRules)) return false;
      } else if (!strcmp(key, "blockPatterns")) {
        ctx_ = "rules.blockPatterns";
        if (!ruleList("blockPatterns", true, blockPatterns)) return false;
      } else if (!strcmp(key, "allowPatterns")) {
        ctx_ = "rules.allowPatterns";
        if (!ruleList("allowPatterns", true, allowPatterns)) return false;
      } else {
        b.ignoredKeys++;
        if (!r_.skipValue()) return false;
      }
    }
    return r_.ok() && join("block", b.blockRules, blockPatterns) &&
           join("allow", b.allowRules, allowPatterns);
  }

  // One list again. Patterns alone would empty the list of domains without saying so.
  bool join(const char* name, rules::RuleListPtr& list, const rules::RuleListPtr& patterns) {
    if (!patterns || !patterns->count()) return true;
    if (!list) return say("rules.%sPatterns needs rules.%s", name, name);
    auto both = std::make_shared<rules::RuleList>(memory_);
    if (!both->reserve(list->bytes() + patterns->bytes()) || !both->addAll(*list) ||
        !both->addAll(*patterns)) {
      noMemory_ = true;
      return say("not enough free memory for the rules");
    }
    list = std::move(both);
    return true;
  }

  bool makeList(clients::DeviceListPtr& list) {
    if (!list) list = clients::makeDeviceList(memory_);
    if (list) return true;
    noMemory_ = true;
    return say("not enough free memory for the devices");
  }
  bool added(bool ok) {
    return ok || say("bans: more than %u devices", static_cast<unsigned>(clients::DeviceList::kMaxBans));
  }

  // An address that no device has (0.x, 127.x) is left out: v0.10.0 took and exported it.
  bool addBan(Backup& b, const clients::DeviceTie& t, bool plain) {
    bool skipped;
    if (!added(b.bans->readBan(t, plain, &skipped))) return false;
    b.ignoredKeys += skipped;
    return true;
  }

  // Addresses, as in every version. A MAC is fine too.
  bool bans(Backup& b) {
    if (!r_.beginArray()) return false;
    b.hasBans = true;
    if (!makeList(b.bans)) return false;
    char text[24];
    while (r_.nextElement()) {
      size_t n = 0;
      clients::DeviceTie t;
      if (r_.peek() != util::JsonReader::Type::kString || !r_.readString(text, sizeof(text), &n))
        return say("bans: invalid IPv4 address");
      t.hasMac = clients::parseMac(text, n, t.mac);
      if (!t.hasMac && !(clients::parseIp(text, n, t.madeFor) && t.madeFor))
        return say("bans: invalid IPv4 address \"%s\"", text);
      if (!addBan(b, t, !t.hasMac)) return false;
    }
    return r_.ok();
  }

  // One device: {"mac", "ip" (the last known), "madeFor" (if another), "shared"} and, for `devices`,
  // {"name", "type"}. Needed is one of the first three.
  bool device(Backup& b, clients::NameEntry& d) {
    char key[16], text[clients::kMaxNameBytes + 32];
    if (!r_.beginObject()) return false;
    while (r_.nextKey(key, sizeof(key))) {
      size_t n = 0;
      if (!strcmp(key, "shared")) {
        if (!r_.readBool(d.shared)) return false;
        continue;
      }
      const bool mac = !strcmp(key, "mac"), name = !strcmp(key, "name");
      const bool ip = !strcmp(key, "ip"), madeFor = !strcmp(key, "madeFor");
      if (!mac && !ip && !madeFor && !name && strcmp(key, "type") != 0) {
        b.ignoredKeys++;
        if (!r_.skipValue()) return false;
        continue;
      }
      if (!r_.readString(text, sizeof(text), &n)) return false;
      if (mac && !(d.hasMac = clients::parseMac(text, n, d.mac)))
        return say("%s: invalid MAC address \"%.40s\"", ctx_, text);
      uint32_t& address = ip ? d.lastIp : d.madeFor;
      if ((ip || madeFor) && !(clients::parseIp(text, n, address) && address))
        return say("%s: invalid IPv4 address \"%.40s\"", ctx_, text);
      size_t nameLen = 0;
      if (name && !clients::parseSavedDeviceName(text, n, d.name, nameLen))
        return say("%s: a name has up to %u characters and no line breaks", ctx_,
                   static_cast<unsigned>(clients::kMaxNameChars));
      if (name) d.nameLen = static_cast<uint8_t>(nameLen);
      if (!mac && !ip && !madeFor && !name && !clients::parseDeviceType(text, n, d.type))
        return say("%s: unknown type \"%.40s\"", ctx_, text);
    }
    if (!r_.ok()) return false;
    if (!d.hasMac && !d.lastIp && !d.madeFor) return say("%s: a device without \"mac\" and \"ip\"", ctx_);
    if (d.shared && !(d.hasMac && (d.lastIp || d.madeFor)))
      return say("%s: a shared MAC address needs an \"ip\"", ctx_);
    return true;
  }

  // Next to `bans`, which has the last known addresses for firmware up to v0.10.0. In any order.
  bool bansByMac(Backup& b) {
    if (!r_.beginArray()) return false;
    b.hasBans = true;
    if (!makeList(b.bans)) return false;
    while (r_.nextElement()) {
      clients::NameEntry d;
      if (!device(b, d) || !addBan(b, d, false)) return false;
    }
    return r_.ok();
  }

  bool devices(Backup& b) {
    if (!r_.beginArray()) return false;
    b.hasNames = true;
    if (!makeList(b.names)) return false;
    while (r_.nextElement()) {
      clients::NameEntry d;
      if (!device(b, d)) return false;
      if (!b.names->readName(d))
        return say("devices: more than %u names", static_cast<unsigned>(clients::DeviceList::kMaxNamed));
    }
    return r_.ok();
  }

  // Each entry passes the checks of the dashboard's form (rules::RewriteTable::add()).
  bool rewrites(Backup& b) {
    if (!r_.beginArray()) return false;
    b.hasRewrites = true;
    b.rewrites = rules::makeRewriteTable(memory_);
    if (!b.rewrites) {
      noMemory_ = true;
      return say("not enough free memory for the rewrites");
    }
    while (r_.nextElement())
      if (!rewrite(b)) return false;
    char name[rules::kRewriteTextMax + 3];
    if (r_.ok() && b.rewrites->loopingAlias(0, name, sizeof(name)))
      return say("rewrites: \"%.60s\": %s", name, rules::rewriteStatusMessage(rules::RewriteStatus::kLoop));
    return r_.ok();
  }

  bool rewrite(Backup& b) {
    char name[rules::kRewriteTextMax + 8] = "", answer[rules::kRewriteTextMax + 8] = "", key[16];
    if (!r_.beginObject()) return false;
    while (r_.nextKey(key, sizeof(key))) {
      if (!strcmp(key, "name")) {
        if (!r_.readString(name, sizeof(name))) return false;
      } else if (!strcmp(key, "answer")) {
        if (!r_.readString(answer, sizeof(answer))) return false;
      } else {
        b.ignoredKeys++;
        if (!r_.skipValue()) return false;
      }
    }
    if (!r_.ok()) return false;
    const rules::RewriteStatus st = b.rewrites->addFromFile(name, answer);
    return rules::rewriteOk(st) || say("rewrites: \"%.60s\": %s", name, rules::rewriteStatusMessage(st));
  }

  bool profiles(Backup& b) {
    if (!r_.beginArray()) return false;
    b.hasProfiles = true;
    b.profiles = family::makeProfileTable(memory_);
    util::Block<char> room(memory_);
    if (!b.profiles || !room.reserve(sizeof(family::ProfileInput))) {
      noMemory_ = true;
      return say("not enough free memory for the profiles");
    }
    while (r_.nextElement()) {
      auto* const in = new (room.data()) family::ProfileInput();
      char why[160] = "";
      if (!family::readProfile(r_, family::Source::kFile, *in, why, sizeof(why)))
        return *why && say("profiles: %s", why);
      b.ignoredKeys += in->ignored;
      uint8_t id = 0;
      family::Status st = b.profiles->put(in->profile, id);
      if (st == family::Status::kOk) st = b.profiles->setDevices(id, in->device, in->devices);
      if (st != family::Status::kOk)
        return say("profiles: \"%.60s\": %s", in->profile.name, family::statusMessage(st));
    }
    return r_.ok();
  }

  util::JsonReader r_;
  char* why_;
  size_t cap_;
  util::Memory memory_;
  bool noMemory_ = false;
  bool message_ = false;
  const char* ctx_ = nullptr;  // top-level key being read (points into run()'s buffer)
};

}  // namespace

bool fieldText(const AppConfig& c, const char* key, char* out, size_t cap) {
  auto put = [&](const char* s) { return static_cast<size_t>(snprintf(out, cap, "%s", s)) < cap; };
  auto num = [&](unsigned v) { return static_cast<size_t>(snprintf(out, cap, "%u", v)) < cap; };
  if (!strcmp(key, "up_pri")) return put(providerName(c.primary));
  if (!strcmp(key, "up_sec")) return put(providerName(c.secondary));
  if (!strcmp(key, "up_doh")) return num(c.dohFallback);
  if (!strcmp(key, "up_plain")) return num(c.plainFallback);
  if (!strcmp(key, "up_cip")) return put(c.customIp);
  if (!strcmp(key, "up_cip2")) return put(c.customIp2);
  if (!strcmp(key, "up_cname")) return put(c.customName);
  if (!strcmp(key, "up_cdoh")) return num(c.customDoh);
  if (!strcmp(key, "pad")) return num(c.padding);
  if (!strcmp(key, "ad")) return num(c.passAd);
  if (!strcmp(key, "blk_ttl")) return num(c.blockedTtl);
  if (!strcmp(key, "ff_canary")) return num(c.firefoxCanary);
  if (!strcmp(key, "icloud")) return num(c.icloudRelay);
  if (!strcmp(key, "priv_rev")) return num(c.privateReverse);
  if (!strcmp(key, "help")) return num(c.helpPage);
  if (!strcmp(key, "btn_pause")) return num(c.buttonPause);
  if (!strcmp(key, "led")) return put(diag::lightModeName(c.light));
  if (!strcmp(key, "led_pin")) return num(c.lightPin);
  if (!strcmp(key, "cname")) return num(c.checks.cname);
  if (!strcmp(key, "rebind")) return num(c.checks.rebind);
  if (!strcmp(key, "stale")) return num(c.serveStale);
  if (!strcmp(key, "find_names")) return num(c.findNames);
  if (!strcmp(key, "tz")) return put(c.timezone);
  if (!strcmp(key, "log")) return num(c.logLevel);
  if (!strcmp(key, "cpu_mhz")) return num(c.cpuMhz);
  if (!strcmp(key, "rb_mode")) return put(sched::rebootModeName(c.reboot.mode));
  if (!strcmp(key, "rb_day")) return num(c.reboot.weekday);
  if (!strcmp(key, "qlog")) return put(diag::queryLogLevelName(c.queryLog));
  if (!strcmp(key, "rb_time")) {
    return static_cast<size_t>(snprintf(out, cap, "%02u:%02u", c.reboot.hour % 24u, c.reboot.minute % 60u)) <
           cap;
  }
  return false;
}

size_t backupTextSize(const Backup& b) {
  size_t n = 4096;  // everything but the rules and rewrites
  for (const rules::RuleListPtr* l : {&b.blockRules, &b.allowRules})
    if (*l) n += (*l)->bytes() + (*l)->count() * 10;  // each rule on its own line, in quotes
  if (b.bans) n += b.bans->bans() * 240;
  if (b.names) n += b.names->named() * (2 * clients::kMaxNameBytes + 280);  // a quote takes two
  if (b.rewrites) n += b.rewrites->size() * (sizeof(rules::RewriteView) + 80);
  if (b.profiles && b.profiles->size()) n += family::kMaxJsonBytes;
  return n;
}

void writeBackup(const Backup& b, const BackupMeta& meta, util::TextBlock& out) {
  util::JsonWriter w(out);
  w.beginObject();
  w.key("format");
  w.value(kBackupFormat);
  w.key("version");
  w.value(kBackupVersion);
  w.key("firmware");
  w.value(meta.firmware);
  w.key("hostname");
  w.value(meta.hostname);
  w.key("exported");
  w.value(meta.exported);

  w.key("settings");
  w.beginObject();
  char text[128];
  for (size_t i = 0; i < kKeyCount; i++) {
    const char* k = kKeys[i];
    if (!fieldText(b.settings, k, text, sizeof(text))) continue;
    if (meta.keep && !meta.keep(k, text)) continue;
    w.key(k);
    switch (kindOf(k)) {
      case Kind::kBool: w.value(strcmp(text, "0") != 0); break;
      case Kind::kNumber: w.value(static_cast<uint32_t>(strtoul(text, nullptr, 10))); break;
      case Kind::kText: w.value(text); break;
    }
  }
  w.endObject();

  w.key("blocklist");
  w.beginObject();
  w.key("url");
  w.value(b.blocklistUrl.c_str());
  char t[6];
  hhmm(t, b.blocklistHour, b.blocklistMinute);
  w.key("time");
  w.value(t);
  w.endObject();

  w.key("rules");
  w.beginObject();
  w.key("block");
  writeRules(w, b.blockRules, false);
  w.key("allow");
  writeRules(w, b.allowRules, false);
  // Apart: 1.0.0 refuses the whole file for one rule with "*", and ignores keys it doesn't know. But as a
  // second blocker it takes no copy with such a key, so none without need.
  if (b.blockRules && b.blockRules->patterns()) {
    w.key("blockPatterns");
    writeRules(w, b.blockRules, true);
  }
  if (b.allowRules && b.allowRules->patterns()) {
    w.key("allowPatterns");
    writeRules(w, b.allowRules, true);
  }
  w.endObject();

  w.key("bans");
  w.beginArray();
  for (size_t i = 0; b.bans && i < b.bans->bans(); i++)
    if (b.bans->ban(i).address()) writeIp(w, b.bans->ban(i).address());
  w.endArray();
  w.key("bansByMac");
  w.beginArray();
  for (size_t i = 0; b.bans && i < b.bans->bans(); i++) {
    if (!b.bans->needsOwnLine(b.bans->ban(i))) continue;
    w.beginObject();
    writeTie(w, b.bans->ban(i));
    w.endObject();
  }
  w.endArray();

  if (b.names) {
    w.key("devices");
    w.beginArray();
  }
  for (size_t i = 0; b.names && i < b.names->named(); i++) {
    const clients::NameEntry& d = b.names->name(i);
    w.beginObject();
    writeTie(w, d);
    w.key("name");
    w.value(d.name);
    w.key("type");
    w.value(clients::deviceTypeName(d.type));
    w.endObject();
  }
  if (b.names) w.endArray();

  if (b.rewrites) {
    w.key("rewrites");
    w.beginArray();
  }
  for (size_t i = 0; b.rewrites && i < b.rewrites->size(); i++) {
    rules::RewriteView v;
    if (!b.rewrites->view(i, 0, v) || !v.permanent()) continue;
    w.beginObject();
    w.key("name");
    w.value(v.domain);
    w.key("answer");
    w.value(v.target);
    w.endObject();
  }
  if (b.rewrites) w.endArray();

  if (b.profiles) {
    w.key("profiles");
    w.beginArray();
    for (size_t i = 0; i < b.profiles->size(); i++) family::writeProfile(w, *b.profiles, b.profiles->at(i));
    w.endArray();
  }
  w.endObject();
  out.push('\n');
}

bool validBlocklistUrl(const char* url, size_t len, const char** why) {
  const char* reason = nullptr;
  if (len > kMaxBlocklistUrl)
    reason = "blocklist.url is too long (max 199 characters)";
  else if (len && (len < 9 || strncmp(url, "https://", 8) != 0))
    reason = "blocklist.url must start with https://";
  for (size_t i = 0; !reason && i < len; i++)
    if (static_cast<unsigned char>(url[i]) <= 0x20 || static_cast<unsigned char>(url[i]) >= 0x7f)
      reason = "blocklist.url: spaces or special characters are not allowed";
  if (why) *why = reason;
  return !reason;
}

bool isDefaultBlocklistUrl(const char* url, size_t len, const char* defaultUrl) {
  const auto is = [&](const char* s) { return s && strlen(s) == len && memcmp(url, s, len) == 0; };
  return len == 0 || is(defaultUrl) || is(kLegacyBlocklistUrl);
}

bool loadBlocklistUrl(hal::IKeyValueStore& kv, const BlocklistUrlKeys& keys, const char* defaultUrl,
                      char* out, size_t cap) {
  if (kv.getString(keys.url, out, cap) && !isDefaultBlocklistUrl(out, strlen(out), defaultUrl)) return false;
  bool moved = false;
  if (kv.getString(keys.url, out, cap)) {  // the default's text, old or current: store nothing
    moved = strcmp(out, kLegacyBlocklistUrl) == 0;
    if (moved) kv.erase(keys.etag);  // that ETag is for the old list
    kv.erase(keys.url);
  }
  snprintf(out, cap, "%s", defaultUrl);
  return moved;
}

const char* blocklistUrlInEffect(const char* url, size_t len, const char* defaultUrl) {
  return isDefaultBlocklistUrl(url, len, defaultUrl) ? defaultUrl : url;
}

const char* saveBlocklistUrl(hal::IKeyValueStore& kv, const BlocklistUrlKeys& keys, const char* defaultUrl,
                             const char* url, size_t len, const char* current) {
  const bool isDefault = isDefaultBlocklistUrl(url, len, defaultUrl);
  const char* next = blocklistUrlInEffect(url, len, defaultUrl);
  if (isDefault) {
    // Nothing stored = the default, wherever a later firmware moves it. Overwritten first: only a
    // write proves that the flash follows (auth::PasswordStore::eraseStored()). If the erase then
    // fails, loadBlocklistUrl() takes the old default's address as "the default" in every version.
    char left[kMaxBlocklistUrl + 1];
    if (kv.getString(keys.url, left, sizeof(left))) {
      if (!kv.setString(keys.url, kLegacyBlocklistUrl)) return nullptr;
      kv.erase(keys.url);
    }
  } else if (!kv.setString(keys.url, url)) {
    return nullptr;
  }
  // After the URL: the updater sends an ETag only to the URL it came from, so a restart in
  // between can't mix them up.
  if (!current || strcmp(next, current) != 0) kv.erase(keys.etag);  // that ETag is for the old list
  return next;
}

bool saveBlocklistTime(hal::IKeyValueStore& kv, const char* hourKey, const char* minuteKey, uint8_t hour,
                       uint8_t minute, uint8_t oldHour) {
  if (!kv.setU32(hourKey, hour)) return false;
  if (kv.setU32(minuteKey, minute)) return true;
  kv.setU32(hourKey, oldHour);
  return false;
}

bool parseBackup(const char* text, size_t len, const AppConfig& current, Backup& out, char* why,
                 size_t whyCap, util::Memory memory) {
  char dummy[4];
  if (!why || !whyCap) why = dummy, whyCap = sizeof(dummy);
  why[0] = 0;
  if (len > kMaxBackupBytes) {
    snprintf(why, whyCap, "file too large (over %u KB)", static_cast<unsigned>(kMaxBackupBytes / 1024));
    return false;
  }
  // A UTF-8 byte order mark (some editors add one) is not JSON.
  if (len >= 3 && memcmp(text, "\xEF\xBB\xBF", 3) == 0) text += 3, len -= 3;
  Parser p(text, len, why, whyCap, memory);
  if (p.run(current, out)) return true;
  out = Backup{};
  out.noMemory = p.noMemory();
  return false;
}

}  // namespace config
