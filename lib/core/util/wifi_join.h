#pragma once
// Wi-Fi join at boot: whether a failed join retries or opens the setup portal.
//
// A network the board has joined before (with the saved credentials) is retried for as
// long as it takes, whatever the disconnect reason: after a power cut or a scheduled
// router reboot the board often starts first, and a mesh router can broadcast its name
// before it accepts clients, failing joins with handshake timeouts (reason 15/204) that
// look like a wrong password. Opening the portal there left the board cycling between
// the setup network and restarts. New Wi-Fi details for a known board: hold BOOT for
// 10 s while it waits, or use the dashboard's Forget Wi-Fi.
//
// Credentials that never worked (a new network, a typo) open the portal after the
// first failed attempt, as before.

#include <atomic>
#include <cstdint>

namespace util {

enum class JoinAction : uint8_t { kRetry, kSetupPortal };

class JoinRetryPolicy {
 public:
  static constexpr uint32_t kFirstDelayMs = 5000;
  static constexpr uint32_t kMaxDelayMs = 30000;
  // How long each attempt may take, joining plus DHCP: a mesh router that is still
  // starting took 16 s to hand out an address, so a shorter limit cut working joins off.
  static constexpr uint32_t kAttemptMs = 30000;

  explicit JoinRetryPolicy(bool joinedBefore) : joinedBefore_(joinedBefore) {}

  // Called after each failed attempt.
  JoinAction onFailure();

  // Pause before the next attempt: 5 s, doubling up to 30 s. Valid after onFailure().
  uint32_t retryDelayMs() const { return delayMs_; }

 private:
  bool joinedBefore_;
  int failures_ = 0;
  uint32_t delayMs_ = kFirstDelayMs;
};

// Why a join attempt failed, as far as the Wi-Fi events prove it. For the setup page.
enum class JoinProblem : uint8_t {
  kNone,
  kPassword,   // found it, but the key handshake failed again and again: probably the password
  kNotFound,   // every search came back without that name
  kNoAddress,  // joined, but no address came
  kUnclear,    // anything else, or a mix
  kSecurity,   // it is there, but its security doesn't fit: WPA only, or another kind than saved
};

// Collects one attempt's events. They come from the Wi-Fi event task; start() and
// problem() are called by the task that waits for the join.
class JoinWatch {
 public:
  // Joined for less than this when time ran out: the router may still have been about to answer.
  static constexpr uint32_t kAddressWaitMs = 10000;

  void start();
  void onAssociated(uint32_t nowMs);
  void onDisconnected(uint16_t reason);  // wifi_err_reason_t
  JoinProblem problem(bool hasPassword, uint32_t nowMs) const;

 private:
  std::atomic<uint16_t> handshakes_{0};  // failed key handshakes
  std::atomic<uint16_t> missing_{0};     // searches that didn't find the network
  std::atomic<uint16_t> unfit_{0};       // found, but not with security we accept
  std::atomic<uint16_t> others_{0};
  std::atomic<bool> associated_{false};
  std::atomic<bool> everAssociated_{false};
  std::atomic<uint32_t> associatedAt_{0};
};

}  // namespace util

namespace util {

// While the board is running: Arduino's auto-reconnect gives up for good on some
// disconnect reasons (e.g. 202 AUTH_FAIL, 210-212 security mismatch), which a mesh router
// can report while it reboots, leaving the board offline until the 10-minute reboot.
// This drives our own reconnect attempts: the first 10 s after the drop, then 20 s later,
// then every 30 s, and asks for a reboot after 10 minutes down as a last resort. A retry
// is held back while the board is associated and waiting for DHCP (up to kDhcpGraceMs
// from the association): restarting the join then would only throw that progress away.
enum class WifiAction : uint8_t { kNone, kReconnect, kReboot };

struct WifiStep {
  WifiAction action = WifiAction::kNone;
  bool wentDown = false;     // first tick without a connection
  bool cameBack = false;     // first tick connected again
  bool heldForDhcp = false;  // a retry was due but the board is waiting for an address
  uint32_t downMs = 0;       // how long it has been (or was) down
  uint32_t attempt = 0;      // reconnect attempt number (with kReconnect)
};

class WifiSupervisor {
 public:
  static constexpr uint32_t kFirstRetryMs = 10000;
  static constexpr uint32_t kMaxRetryMs = 30000;
  static constexpr uint32_t kRebootAfterMs = 600000;
  static constexpr uint32_t kDhcpGraceMs = 30000;

  // Called every couple of seconds. `connected` = has an IP; `associated` = joined the
  // access point (with or without an IP yet). Wrap-safe millis().
  WifiStep tick(bool connected, bool associated, uint32_t nowMs);
  bool down() const { return down_; }

 private:
  bool down_ = false;
  uint32_t downSince_ = 0;
  uint32_t nextAt_ = 0;
  uint32_t delay_ = kFirstRetryMs;
  uint32_t attempts_ = 0;
  bool associated_ = false;
  uint32_t associatedSince_ = 0;
};

}  // namespace util
