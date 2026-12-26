#pragma once
// Optional static IPv4 address (ARCHITECTURE.md §8.3). A new one is only tried: unless
// someone logs in to the dashboard at it, the board goes back to DHCP after 10 minutes or
// at the next restart, so a wrong address can't lock the owner out.

#include <atomic>
#include <cstdint>

#include "hal/kv_store.h"

namespace config {

struct AppConfig;

struct StaticIp {
  bool enabled = false;  // false: DHCP, and the other fields are unused
  char address[16] = "";
  char mask[16] = "255.255.255.0";
  char gateway[16] = "";
};

// Dotted quad to host byte order.
bool parseIpv4(const char* text, uint32_t& out);

// nullptr if usable, else why not.
const char* checkStaticIp(const StaticIp& ip);

bool sameAddressing(const StaticIp& a, const StaticIp& b);

// Back to DHCP from the next boot on.
bool useDhcp(hal::IKeyValueStore& kv);

// keep() runs in the web task, expired() in the maintenance task: whichever comes first
// wins.
class StaticIpTrial {
 public:
  // "<state><address>": tied to the address, so a marker left by a failed or interrupted
  // change to another address doesn't put a confirmed one back on trial. (After a failed
  // gateway or mask change it can: at worst the board returns to DHCP.)
  static constexpr const char* kKey = "ip_trial";
  static constexpr uint32_t kTrialMs = 10 * 60 * 1000;

  explicit StaticIpTrial(hal::IKeyValueStore& kv) : kv_(kv) {}

  // Before saving a new static IP: the next boot tries it. False: NVS failed, don't save it.
  bool prepare(const StaticIp& ip);
  // At boot, with the loaded settings: starts a prepared trial, or drops an address whose
  // trial ended without a login (cfg.ip.enabled becomes false; returns true).
  bool onBoot(AppConfig& cfg);
  bool active() const { return state_.load() == State::kTrying; }
  // Logged in at the new address: keep it. False if the trial is over, or if NVS failed: it
  // then goes on, so the next login tries again.
  bool keep();
  // Called regularly once Wi-Fi is up (the first call starts the clock). True once, when
  // time is up: DHCP is saved and the caller restarts the board.
  bool expired(uint32_t nowMs);

 private:
  enum class State : uint8_t { kNone, kTrying, kOver };

  hal::IKeyValueStore& kv_;
  std::atomic<State> state_{State::kNone};
  bool started_ = false;
  uint32_t startMs_ = 0;
};

}  // namespace config
