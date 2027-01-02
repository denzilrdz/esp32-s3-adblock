#include "config/config.h"

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <initializer_list>

#include "util/civil_time.h"

namespace config {

namespace {

constexpr uint32_t kSchemaVersion = 1;

struct ProviderInfo {
  const char* name;
  const char* verifyName;
  const char* ip1;
  const char* ip2;
  bool doh;
};

// Hard-coded IPs: no plaintext bootstrap lookup. Quad9's DoH needs HTTP/2, which
// this platform lacks, so Quad9 is DoT only (ARCHITECTURE.md §7.1).
const ProviderInfo kCloudflare = {"cloudflare", "cloudflare-dns.com", "1.1.1.1", "1.0.0.1", true};
const ProviderInfo kQuad9 = {"quad9", "dns.quad9.net", "9.9.9.9", "149.112.112.112", false};

bool parseBool(const char* v, bool& out) {
  if (!strcmp(v, "1") || !strcmp(v, "true") || !strcmp(v, "on")) return out = true, true;
  if (!strcmp(v, "0") || !strcmp(v, "false") || !strcmp(v, "off")) return out = false, true;
  return false;
}

bool parseU32(const char* v, uint32_t min, uint32_t max, uint32_t& out) {
  if (!*v) return false;
  char* end = nullptr;
  const unsigned long n = strtoul(v, &end, 10);
  if (*end || n < min || n > max) return false;
  out = static_cast<uint32_t>(n);
  return true;
}

bool validIpv4(const char* v) {
  uint32_t ip = 0;
  return parseIpv4(v, ip);
}

bool validHostname(const char* v) {
  const size_t n = strlen(v);
  if (n < 3 || n > 63 || !strchr(v, '.') || v[0] == '.' || v[n - 1] == '.') return false;
  for (const char* p = v; *p; p++)
    if (!((*p >= 'a' && *p <= 'z') || (*p >= '0' && *p <= '9') || *p == '-' || *p == '.')) return false;
  return !strstr(v, "..");
}

bool validDeviceHostname(const char* v) {
  const size_t n = strlen(v);
  if (!n || n > kHostnameMax || v[0] == '-' || v[n - 1] == '-') return false;
  for (const char* p = v; *p; p++)
    if (!((*p >= 'a' && *p <= 'z') || (*p >= '0' && *p <= '9') || *p == '-')) return false;
  return true;
}

bool validTimezone(const char* v) {
  const size_t n = strlen(v);
  if (n < 3 || n > 47) return false;
  for (const char* p = v; *p; p++) {
    const char c = *p;
    if (!((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') ||
          strchr("+-:,./<>", c)))
      return false;
  }
  return true;
}

template <size_t N>
bool copyIf(char (&dst)[N], const char* v, bool ok) {
  const size_t len = strlen(v);
  if (!ok || len >= N) return false;
  memcpy(dst, v, len + 1);
  return true;
}

const ProviderInfo* info(Provider p) {
  switch (p) {
    case Provider::kCloudflare: return &kCloudflare;
    case Provider::kQuad9: return &kQuad9;
    default: return nullptr;
  }
}

// A power cut between two writes of save() can leave a pair that validate() refuses, such as the
// same provider twice after a swap. Only that is replaced, by the other built-in provider: a reset
// of everything would also allow plain DNS again. In a swap of the two that gives the new pair.
void repairProviders(AppConfig& c) {
  const auto usable = [&](Provider p) { return p != Provider::kCustom || (*c.customIp && *c.customName); };
  const auto other = [](Provider p) {
    return p == Provider::kCloudflare ? Provider::kQuad9 : Provider::kCloudflare;
  };
  if (c.primary == Provider::kNone || !usable(c.primary)) c.primary = other(c.secondary);
  if (c.secondary == c.primary || !usable(c.secondary)) c.secondary = other(c.primary);
}

}  // namespace

const char* providerName(Provider p) {
  switch (p) {
    case Provider::kCloudflare: return "cloudflare";
    case Provider::kQuad9: return "quad9";
    case Provider::kCustom: return "custom";
    case Provider::kNone: return "none";
  }
  return "none";
}

bool parseProvider(const char* s, Provider& out) {
  for (Provider p : {Provider::kCloudflare, Provider::kQuad9, Provider::kCustom, Provider::kNone})
    if (!strcmp(s, providerName(p))) return out = p, true;
  return false;
}

SetResult setField(AppConfig& c, const char* key, const char* raw) {
  if (!key || !raw) return SetResult::kInvalid;
  // Ignore surrounding whitespace: values are often pasted into the dashboard.
  auto space = [](char ch) { return ch == ' ' || ch == '\t' || ch == '\r' || ch == '\n'; };
  while (space(*raw)) raw++;
  size_t len = strlen(raw);
  while (len && space(raw[len - 1])) len--;
  char v[128];
  if (len >= sizeof(v)) return SetResult::kInvalid;
  memcpy(v, raw, len);
  v[len] = 0;
  bool ok = false;
  uint32_t n = 0;
  if (!strcmp(key, "hostname")) {
    for (size_t i = 0; i < len; i++)
      if (v[i] >= 'A' && v[i] <= 'Z') v[i] += 'a' - 'A';
    ok = copyIf(c.hostname, v, validDeviceHostname(v));
  } else if (!strcmp(key, "ip_mode")) {
    ok = !strcmp(v, "static") || !strcmp(v, "dhcp");
    if (ok) c.ip.enabled = !strcmp(v, "static");
  } else if (!strcmp(key, "ip_addr"))
    ok = copyIf(c.ip.address, v, !*v || validIpv4(v));
  else if (!strcmp(key, "ip_mask"))
    ok = copyIf(c.ip.mask, v, !*v || validIpv4(v));
  else if (!strcmp(key, "ip_gw"))
    ok = copyIf(c.ip.gateway, v, !*v || validIpv4(v));
  else if (!strcmp(key, "up_pri"))
    ok = parseProvider(v, c.primary);
  else if (!strcmp(key, "up_sec"))
    ok = parseProvider(v, c.secondary);
  else if (!strcmp(key, "up_doh"))
    ok = parseBool(v, c.dohFallback);
  else if (!strcmp(key, "up_plain"))
    ok = parseBool(v, c.plainFallback);
  else if (!strcmp(key, "up_cip"))
    ok = copyIf(c.customIp, v, !*v || validIpv4(v));
  else if (!strcmp(key, "up_cip2"))
    ok = copyIf(c.customIp2, v, !*v || validIpv4(v));
  else if (!strcmp(key, "up_cname"))
    ok = copyIf(c.customName, v, !*v || validHostname(v));
  else if (!strcmp(key, "up_cdoh"))
    ok = parseBool(v, c.customDoh);
  else if (!strcmp(key, "pad"))
    ok = parseBool(v, c.padding);
  else if (!strcmp(key, "ad"))
    ok = parseBool(v, c.passAd);
  else if (!strcmp(key, "blk_ttl"))
    ok = parseU32(v, 0, 3600, c.blockedTtl);
  else if (!strcmp(key, "ff_canary"))
    ok = parseBool(v, c.firefoxCanary);
  else if (!strcmp(key, "icloud"))
    ok = parseBool(v, c.icloudRelay);
  else if (!strcmp(key, "priv_rev"))
    ok = parseBool(v, c.privateReverse);
  else if (!strcmp(key, "cname"))
    ok = parseBool(v, c.checks.cname);
  else if (!strcmp(key, "rebind"))
    ok = parseBool(v, c.checks.rebind);
  else if (!strcmp(key, "stale"))
    ok = parseBool(v, c.serveStale);
  else if (!strcmp(key, "find_names"))
    ok = parseBool(v, c.findNames);
  else if (!strcmp(key, "help"))
    ok = parseBool(v, c.helpPage);
  else if (!strcmp(key, "btn_pause"))
    ok = parseBool(v, c.buttonPause);
  else if (!strcmp(key, "led"))
    ok = diag::parseLightMode(v, c.light);
  else if (!strcmp(key, "led_pin")) {
    ok = parseU32(v, 0, 48, n) && diag::validLightPin(n);
    if (ok) c.lightPin = static_cast<uint8_t>(n);
  } else if (!strcmp(key, "tz"))
    ok = copyIf(c.timezone, v, validTimezone(v));
  else if (!strcmp(key, "log")) {
    ok = parseU32(v, 0, 3, n);
    if (ok) c.logLevel = static_cast<uint8_t>(n);
  } else if (!strcmp(key, "cpu_mhz")) {
    ok = !strcmp(v, "160") || !strcmp(v, "240");
    if (ok) c.cpuMhz = !strcmp(v, "160") ? 160 : 240;
  } else if (!strcmp(key, "rb_mode")) {
    ok = sched::parseRebootMode(v, c.reboot.mode);
  } else if (!strcmp(key, "rb_day")) {
    ok = parseU32(v, 0, 6, n);
    if (ok) c.reboot.weekday = static_cast<uint8_t>(n);
  } else if (!strcmp(key, "rb_time")) {
    ok = util::parseHhMm(v, c.reboot.hour, c.reboot.minute);
  } else if (!strcmp(key, "qlog")) {
    ok = diag::parseQueryLogLevel(v, c.queryLog);
  } else {
    return SetResult::kUnknownKey;
  }
  return ok ? SetResult::kOk : SetResult::kInvalid;
}

const char* fieldError(const char* key) {
  static constexpr struct {
    const char* key;
    const char* text;
  } kTexts[] = {
      {"hostname", "Device name: use 1 to 31 letters, digits or hyphens, with no hyphen at either end."},
      {"ip_mode", "Address: choose automatic or fixed."},
      {"ip_addr", "Fixed address: enter numbers like 192.168.1.50."},
      {"ip_mask", "Subnet mask: enter numbers like 255.255.255.0."},
      {"ip_gw", "Router address: enter numbers like 192.168.1.1."},
      {"up_pri", "Main DNS provider: pick one from the list."},
      {"up_sec", "Backup DNS provider: pick one from the list."},
      {"up_cip", "Custom DNS address: enter numbers like 9.9.9.9."},
      {"up_cip2", "Second custom DNS address: enter numbers like 149.112.112.112."},
      {"up_cname", "Server name: enter a name like dns.example.com."},
      {"blk_ttl", "How long devices remember a blocked name: enter 0 to 3600 seconds."},
      {"tz", "Time zone: that isn't a valid setting. Pick a city from the list."},
      {"log", "Log detail: enter a number from 0 to 3."},
      {"cpu_mhz", "CPU speed: choose 160 or 240 MHz."},
      {"rb_mode", "Restart schedule: choose off, daily or weekly."},
      {"rb_day", "Restart day: pick a day of the week."},
      {"rb_time", "Restart time: enter a time like 04:30."},
      {"qlog", "Query log: choose full, anon or off."},
      {"led", "Status light: choose off, problems or always."},
      {"led_pin", "Status light: its pin can only be 48 or 38."},
  };
  if (!key) return "Unknown setting.";
  for (const auto& t : kTexts)
    if (!strcmp(key, t.key)) return t.text;
  for (const char* k : {"up_doh", "up_plain", "up_cdoh", "pad", "ad", "ff_canary", "icloud", "priv_rev",
                        "help", "btn_pause", "cname", "rebind", "find_names", "stale"})
    if (!strcmp(key, k)) return "This setting can only be on (1) or off (0).";
  return "Unknown setting.";
}

bool validate(const AppConfig& c, const char** why) {
  const char* reason = nullptr;
  if (!validDeviceHostname(c.hostname))
    reason = fieldError("hostname");
  else if (c.cpuMhz != 160 && c.cpuMhz != 240)
    reason = fieldError("cpu_mhz");
  else if (c.primary == Provider::kNone)
    reason = "Choose a main DNS provider.";
  else if (c.primary == c.secondary)
    reason = "The main and the backup DNS provider must be different.";
  else if ((c.primary == Provider::kCustom || c.secondary == Provider::kCustom) &&
           (!*c.customIp || !*c.customName))
    reason = "Your own DNS provider needs an address and a server name.";
  else if (c.ip.enabled)
    reason = checkStaticIp(c.ip);
  if (reason && why) *why = reason;
  return !reason;
}

bool load(const hal::IKeyValueStore& kv, AppConfig& c) {
  uint32_t ver = 0;
  if (!kv.getU32("cfg_ver", ver)) return true;  // nothing saved yet: defaults
  if (ver > kSchemaVersion) return false;       // written by newer firmware: keep defaults
  char buf[64];
  const char* textKeys[] = {"up_pri",  "up_sec",  "up_cip",  "up_cip2",  "up_cname",
                            "tz",      "rb_mode", "rb_time", "hostname", "ip_mode",
                            "ip_addr", "ip_mask", "ip_gw",   "qlog",     "led"};
  for (const char* k : textKeys)
    if (kv.getString(k, buf, sizeof(buf))) setField(c, k, buf);
  const char* u32Keys[] = {"up_doh", "up_plain", "up_cdoh",    "pad",     "ad",   "blk_ttl",   "ff_canary",
                           "icloud", "priv_rev", "log",        "rb_day",  "help", "btn_pause", "led_pin",
                           "cname",  "rebind",   "find_names", "cpu_mhz", "stale"};
  for (const char* k : u32Keys) {
    uint32_t v;
    if (kv.getU32(k, v)) {
      snprintf(buf, sizeof(buf), "%u", static_cast<unsigned>(v));
      setField(c, k, buf);
    }
  }
  if (c.ip.enabled && checkStaticIp(c.ip)) c.ip.enabled = false;  // corrupt: DHCP, keep the rest
  repairProviders(c);  // setField() has checked everything else, one by one
  return true;
}

bool save(hal::IKeyValueStore& kv, const AppConfig& c) {
  bool ok = kv.setString("up_pri", providerName(c.primary)) &&
            kv.setString("up_sec", providerName(c.secondary)) && kv.setString("up_cip", c.customIp) &&
            kv.setString("up_cip2", c.customIp2) && kv.setString("up_cname", c.customName) &&
            kv.setString("tz", c.timezone) && kv.setU32("up_doh", c.dohFallback) &&
            kv.setU32("up_plain", c.plainFallback) && kv.setU32("up_cdoh", c.customDoh) &&
            kv.setU32("pad", c.padding) && kv.setU32("ad", c.passAd) && kv.setU32("blk_ttl", c.blockedTtl) &&
            kv.setU32("ff_canary", c.firefoxCanary) && kv.setU32("icloud", c.icloudRelay) &&
            kv.setU32("priv_rev", c.privateReverse) && kv.setU32("log", c.logLevel) &&
            kv.setU32("help", c.helpPage) && kv.setU32("btn_pause", c.buttonPause) &&
            kv.setString("led", diag::lightModeName(c.light)) && kv.setU32("led_pin", c.lightPin) &&
            kv.setU32("cname", c.checks.cname) && kv.setU32("rebind", c.checks.rebind) &&
            kv.setU32("find_names", c.findNames) && kv.setU32("cpu_mhz", c.cpuMhz) &&
            kv.setU32("stale", c.serveStale);
  char hhmm[6];
  snprintf(hhmm, sizeof(hhmm), "%02u:%02u", c.reboot.hour % 24u, c.reboot.minute % 60u);
  ok = ok && kv.setString("rb_mode", sched::rebootModeName(c.reboot.mode)) &&
       kv.setU32("rb_day", c.reboot.weekday) && kv.setString("rb_time", hhmm) &&
       kv.setString("qlog", diag::queryLogLevelName(c.queryLog));
  ok = ok && kv.setString("ip_addr", c.ip.address) && kv.setString("ip_mask", c.ip.mask) &&
       kv.setString("ip_gw", c.ip.gateway) && kv.setString("ip_mode", c.ip.enabled ? "static" : "dhcp");
  return ok && kv.setString("hostname", c.hostname) && kv.setU32("cfg_ver", kSchemaVersion);
}

const char* const kKeys[] = {"up_pri",   "up_sec",   "up_doh",     "up_plain",  "up_cip",  "up_cip2",
                             "up_cname", "up_cdoh",  "pad",        "ad",        "blk_ttl", "ff_canary",
                             "icloud",   "priv_rev", "tz",         "log",       "rb_mode", "rb_day",
                             "rb_time",  "qlog",     "help",       "btn_pause", "led",     "led_pin",
                             "cname",    "rebind",   "find_names", "cpu_mhz",   "stale"};
const size_t kKeyCount = sizeof(kKeys) / sizeof(kKeys[0]);

bool requiresRestart(const AppConfig& a, const AppConfig& b) {
  return a.cpuMhz != b.cpuMhz || strcmp(a.hostname, b.hostname) != 0 || !sameAddressing(a.ip, b.ip) ||
         a.primary != b.primary || a.secondary != b.secondary || a.dohFallback != b.dohFallback ||
         a.plainFallback != b.plainFallback || strcmp(a.customIp, b.customIp) != 0 ||
         strcmp(a.customIp2, b.customIp2) != 0 || strcmp(a.customName, b.customName) != 0 ||
         a.customDoh != b.customDoh || a.padding != b.padding || a.passAd != b.passAd ||
         a.blockedTtl != b.blockedTtl || a.firefoxCanary != b.firefoxCanary ||
         a.icloudRelay != b.icloudRelay || a.privateReverse != b.privateReverse;
}

size_t buildChain(const AppConfig& c, Endpoint* out, size_t max) {
  size_t n = 0;
  auto add = [&](upstream::TransportKind kind, const char* name, const char* ip, const char* verify,
                 uint16_t port) {
    if (n >= max || !ip || !*ip) return;
    Endpoint& e = out[n++];
    e.kind = kind;
    snprintf(e.name, sizeof(e.name), "%s", name);
    snprintf(e.ip, sizeof(e.ip), "%s", ip);
    snprintf(e.verifyName, sizeof(e.verifyName), "%s", verify ? verify : "");
    e.port = port;
  };
  struct Resolved {
    const char* label;
    const char* verify;
    const char* ip1;
    const char* ip2;
    bool doh;
  };
  Resolved list[2];
  size_t count = 0;
  for (Provider p : {c.primary, c.secondary}) {
    if (p == Provider::kNone) continue;
    if (p == Provider::kCustom) {
      list[count++] = {"custom", c.customName, c.customIp, c.customIp2, c.customDoh};
    } else {
      const ProviderInfo* pi = info(p);
      list[count++] = {pi->name, pi->verifyName, pi->ip1, pi->ip2, pi->doh};
    }
  }
  char name[24];
  for (size_t i = 0; i < count; i++) {
    snprintf(name, sizeof(name), "%s-dot", list[i].label);
    add(upstream::TransportKind::kDoT, name, list[i].ip1, list[i].verify, 853);
    snprintf(name, sizeof(name), "%s-dot-2", list[i].label);
    add(upstream::TransportKind::kDoT, name, list[i].ip2, list[i].verify, 853);
  }
  if (c.dohFallback)
    for (size_t i = 0; i < count; i++) {
      if (!list[i].doh) continue;
      snprintf(name, sizeof(name), "%s-doh", list[i].label);
      add(upstream::TransportKind::kDoH, name, list[i].ip1, list[i].verify, 443);
      snprintf(name, sizeof(name), "%s-doh-2", list[i].label);
      add(upstream::TransportKind::kDoH, name, list[i].ip2, list[i].verify, 443);
    }
  if (c.plainFallback)
    for (size_t i = 0; i < count; i++) {
      snprintf(name, sizeof(name), "%s-udp", list[i].label);
      add(upstream::TransportKind::kUdp, name, list[i].ip1, nullptr, 53);
    }
  return n;
}

}  // namespace config
