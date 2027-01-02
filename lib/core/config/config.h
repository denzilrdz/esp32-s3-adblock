#pragma once
// User-facing settings (ARCHITECTURE.md §8): validated, stored in NVS through
// IKeyValueStore, edited from the dashboard as key=value form fields. Blocklist URL
// and update time are owned by the blocklist manager (its own NVS keys).

#include <cstddef>
#include <cstdint>

#include "config/static_ip.h"
#include "diag/query_log.h"
#include "diag/status_light.h"
#include "dns/answer_check.h"
#include "hal/kv_store.h"
#include "sched/reboot_schedule.h"
#include "upstream/transport.h"

namespace config {

enum class Provider : uint8_t { kCloudflare, kQuad9, kCustom, kNone };

const char* providerName(Provider p);
bool parseProvider(const char* s, Provider& out);

// Arduino NetworkManager uses a 32-byte buffer including the terminating NUL.
inline constexpr size_t kHostnameMax = 31;

struct AppConfig {
  char hostname[kHostnameMax + 1] = "s3adblock";
  StaticIp ip;  // ip_mode (dhcp|static), ip_addr, ip_mask, ip_gw
  Provider primary = Provider::kCloudflare;
  Provider secondary = Provider::kQuad9;
  bool dohFallback = true;    // DNS-over-HTTPS when port 853 is blocked
  bool plainFallback = true;  // plain DNS when every encrypted upstream is down
  char customIp[16] = "";     // custom DoT provider
  char customIp2[16] = "";
  char customName[64] = "";  // TLS name to verify, e.g. dns.example.net
  bool customDoh = false;    // custom provider also serves DoH at /dns-query
  bool serveStale = true;    // "stale": old answers while no provider answers (§7.4), applied live
  bool padding = true;       // RFC 7830/8467 query padding
  bool passAd = true;        // pass the DNSSEC AD bit from encrypted upstreams
  uint32_t blockedTtl = 10;
  bool firefoxCanary = true;
  bool icloudRelay = false;
  bool privateReverse = true;
  dns::AnswerChecks checks;  // "cname" (on) and "rebind" (off), applied live
  bool findNames = true;     // "find_names": names of devices from the network (§5.9), applied live
  bool helpPage = false;     // "help": /help, without a login (lib/core/help), applied live
  char timezone[48] = "UTC0";
  uint16_t cpuMhz = 240;                                      // fixed CPU clock, applied at boot
  uint8_t logLevel = 2;                                       // 0 error .. 3 debug
  sched::RebootPlan reboot;                                   // scheduled reboot, off by default
  diag::QueryLogLevel queryLog = diag::QueryLogLevel::kFull;  // qlog (full|anon|off), applied live
  bool buttonPause = false;                       // "btn_pause": a short press of BOOT pauses, applied live
  diag::LightMode light = diag::LightMode::kOff;  // "led" (off|problems|always), applied live
  uint8_t lightPin = diag::kLightPin;             // "led_pin" (48|38), applied live
};

enum class SetResult { kOk, kUnknownKey, kInvalid };

// Sets one field from text (dashboard form). Keys are the NVS keys below; the reboot
// schedule is rb_mode (off|daily|weekly), rb_day (0 = Sunday .. 6) and rb_time (HH:MM).
SetResult setField(AppConfig& cfg, const char* key, const char* value);
// What to tell the owner when setField() refuses a value of `key`. Never nullptr.
const char* fieldError(const char* key);
// Cross-field checks after a batch of setField() calls. `why` gets a reason.
bool validate(const AppConfig& cfg, const char** why);

bool load(const hal::IKeyValueStore& kv, AppConfig& out);  // missing keys keep defaults
bool save(hal::IKeyValueStore& kv, const AppConfig& cfg);

// Portable settings keys, in stable order (backup export/import). The device
// hostname and static IP are deliberately excluded: restoring a backup must not rename a
// board or put two boards on one address.
extern const char* const kKeys[];
extern const size_t kKeyCount;

// Upstream changes rebuild the transports; changing the hostname or static IP requires a
// restart too.
bool requiresRestart(const AppConfig& before, const AppConfig& after);

struct Endpoint {
  upstream::TransportKind kind = upstream::TransportKind::kDoT;
  char name[24] = "";
  char ip[16] = "";
  char verifyName[64] = "";
  uint16_t port = 0;
};

// Ordered upstream chain for the forwarder: DoT (primary, secondary), then DoH,
// then plain UDP if allowed. Returns the number written (<= max).
size_t buildChain(const AppConfig& cfg, Endpoint* out, size_t max);

}  // namespace config
