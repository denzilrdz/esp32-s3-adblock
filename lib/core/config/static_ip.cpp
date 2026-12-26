#include "config/static_ip.h"

#include <cstring>
#include <initializer_list>

#include "config/config.h"
#include "util/net.h"

namespace config {

namespace {
constexpr uint32_t kPrepared = 1;  // saved, not booted yet
constexpr uint32_t kTried = 2;     // booted once without a login so far
}  // namespace

bool parseIpv4(const char* v, uint32_t& out) {
  uint32_t ip = 0;
  int parts = 0;
  const char* p = v;
  while (*p) {
    uint32_t n = 0;
    int digits = 0;
    while (*p >= '0' && *p <= '9') {
      if (++digits > 3) return false;
      n = n * 10 + static_cast<uint32_t>(*p++ - '0');
    }
    if (!digits || n > 255 || ++parts > 4) return false;
    ip = ip << 8 | n;
    if (*p == '.') {
      if (!*++p) return false;
    } else if (*p) {
      return false;
    }
  }
  if (parts != 4) return false;
  out = ip;
  return true;
}

const char* checkStaticIp(const StaticIp& s) {
  uint32_t ip = 0, mask = 0, gw = 0;
  if (!parseIpv4(s.address, ip)) return "static IP: enter an address";
  if (!parseIpv4(s.mask, mask)) return "static IP: enter a subnet mask";
  if (!parseIpv4(s.gateway, gw)) return "static IP: enter the gateway (your router's address)";
  const uint32_t host = ~mask;
  // Contiguous, /8 to /30. (Arduino's WiFi.config() also needs the mask to start with 255.)
  if ((host & (host + 1)) != 0 || host < 3 || host > 0x00FFFFFF)
    return "static IP: the subnet mask is not valid";
  if (!util::isPrivateIpv4(ip) || (ip >> 24) == 127 || (ip >> 16) == 0xA9FE)
    return "static IP: use a private address (192.168.x.x, 10.x.x.x or 172.16-31.x.x)";
  if ((ip & mask) != (gw & mask)) return "static IP: the gateway must be in the same subnet";
  if (ip == gw) return "static IP: the address and the gateway must differ";
  for (uint32_t a : {ip, gw})
    if ((a & host) == 0 || (a & host) == host)
      return "static IP: that is the subnet's network or broadcast address";
  return nullptr;
}

bool sameAddressing(const StaticIp& a, const StaticIp& b) {
  if (a.enabled != b.enabled) return false;
  return !a.enabled ||
         (!strcmp(a.address, b.address) && !strcmp(a.mask, b.mask) && !strcmp(a.gateway, b.gateway));
}

bool useDhcp(hal::IKeyValueStore& kv) {
  char mode[8];
  if (!kv.getString("ip_mode", mode, sizeof(mode)) || !strcmp(mode, "dhcp")) return true;
  return kv.setString("ip_mode", "dhcp");
}

bool StaticIpTrial::prepare() {
  return kv_.setU32(kKey, kPrepared);
}

void StaticIpTrial::onBoot(AppConfig& cfg) {
  uint32_t v = 0;
  if (!cfg.ip.enabled || !kv_.getU32(kKey, v) || (v != kPrepared && v != kTried)) return;
  // Recorded before it is used: if the address turns out to be wrong, any restart is a way
  // out. If that can't be written, don't risk it.
  if (v == kPrepared && kv_.setU32(kKey, kTried)) {
    state_.store(State::kTrying);
    return;
  }
  cfg.ip.enabled = false;
  useDhcp(kv_);  // if this fails, the marker still says kTried: same result next boot
}

bool StaticIpTrial::keep() {
  State expected = State::kTrying;
  if (!state_.compare_exchange_strong(expected, State::kNone)) return false;
  return kv_.setU32(kKey, 0);
}

bool StaticIpTrial::expired(uint32_t nowMs) {
  if (!active()) return false;
  if (!started_) {
    started_ = true;
    startMs_ = nowMs;
  }
  if (nowMs - startMs_ < kTrialMs) return false;
  State expected = State::kTrying;
  if (!state_.compare_exchange_strong(expected, State::kOver)) return false;
  useDhcp(kv_);
  return true;
}

}  // namespace config
