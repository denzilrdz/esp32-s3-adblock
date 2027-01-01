#pragma once
// When a freshly updated firmware image (still "pending verify") is kept or rolled
// back (ARCHITECTURE.md §9). The bootloader only rolls back on the next reset, so both
// a running image that never gets healthy and one stuck before loop() runs (e.g. a
// Wi-Fi regression in setup(): known networks are retried forever) must reset it.

#include <atomic>
#include <cstdint>

namespace diag {

enum class OtaVerdict : uint8_t { kWait, kMarkValid, kRollback };

struct OtaHealthInput {
  uint32_t uptimeMs = 0;
  bool wifi = false;        // connected with an address
  bool dnsRunning = false;  // the DNS service started
  bool webAnswers = false;  // the dashboard answered a local request, or the owner (OwnerAnswered)
  uint32_t outageMs = 0;    // Wi-Fi or DNS missing for so long without a break (OtaOutage)
};

constexpr uint32_t kOtaHealthyAfterMs = 60000;    // healthy for this long: keep it
constexpr uint32_t kOtaGiveUpMs = 5 * 60000;      // so long without Wi-Fi or DNS: roll back
constexpr uint32_t kOtaBootGuardMs = 10 * 60000;  // setup() never finished: roll back

// Upstream reachability is deliberately not required: an ISP outage must not roll
// back good firmware. A dashboard that doesn't answer only delays the verdict, it
// never rolls back by itself: any LAN host can keep the single web task busy with a
// slow request, and must not be able to force a downgrade to an older (possibly
// vulnerable) image that way. An image whose dashboard really is broken stays
// "pending verify", and the bootloader rolls it back at the next restart.
// Such a trial can last for hours, so a short loss of Wi-Fi (a restarting router, a forced
// disconnect) must not end it either: only one of kOtaGiveUpMs without a break does.
inline OtaVerdict otaVerdict(const OtaHealthInput& in) {
  const bool running = in.wifi && in.dnsRunning;
  if (running && in.webAnswers && in.uptimeMs > kOtaHealthyAfterMs) return OtaVerdict::kMarkValid;
  if (!running && in.outageMs > kOtaGiveUpMs) return OtaVerdict::kRollback;
  return OtaVerdict::kWait;
}

// OtaHealthInput::outageMs. Called every 2 s, by one task.
class OtaOutage {
 public:
  // Longer between two calls (the task was busy with a download): what happened meanwhile isn't
  // known, so an outage counts anew.
  static constexpr uint32_t kMaxGapMs = 30000;

  // `running`: Wi-Fi and DNS. nowMs: since the start, 32 bits. As long as they never came, the outage
  // began with the start.
  uint32_t tick(bool running, uint32_t nowMs) {
    const bool gap = ticked_ && nowMs - lastMs_ > kMaxGapMs;
    if (running || wasRunning_ || gap) sinceMs_ = nowMs;
    wasRunning_ = running;
    ticked_ = true;
    lastMs_ = nowMs;
    return nowMs - sinceMs_;
  }

 private:
  bool ticked_ = false, wasRunning_ = false;
  uint32_t lastMs_ = 0, sinceMs_ = 0;
};

// The owner used the dashboard of the new image. That proves what the request the board sends to itself
// proves, and a board whose own request never gets through would stay on trial for ever. It
// replaces only that one piece of evidence: Wi-Fi, DNS and the minute are still needed.
// The web task calls everything but seen().
class OwnerAnswered {
 public:
  void loggedIn() { loggedIn_ = true; }  // a request passed the login; it isn't answered yet
  void dropped() { loggedIn_ = false; }  // its connection broke off
  // The server is done with the request. A handler that hangs or crashes never gets here.
  void requestEnded(uint32_t uptimeMs) {
    if (loggedIn_ && uptimeMs > kOtaHealthyAfterMs) seen_.store(true);
    loggedIn_ = false;
  }
  bool seen() const { return seen_.load(); }

 private:
  bool loggedIn_ = false;
  std::atomic<bool> seen_{false};
};

// A reset with the BOOT button during the trial waits until it is over, but not for ever: nobody
// expects the password to go hours after the button was held.
class WaitingReset {
 public:
  enum class Due : uint8_t { kNo, kNow, kForgotten };
  static constexpr uint32_t kForgetMs = 10 * 60000;

  void ask(uint32_t nowMs) {
    asked_ = true;
    askedMs_ = nowMs;
  }
  // `allowed`: no trial (any more). kNow and kForgotten come once.
  Due tick(bool allowed, uint32_t nowMs) {
    if (!asked_) return Due::kNo;
    const bool late = nowMs - askedMs_ > kForgetMs;
    if (!late && !allowed) return Due::kNo;
    asked_ = false;
    return late ? Due::kForgotten : Due::kNow;
  }

 private:
  bool asked_ = false;
  uint32_t askedMs_ = 0;
};

}  // namespace diag
