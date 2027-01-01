#include "util/wifi_join.h"

namespace util {

JoinAction JoinRetryPolicy::onFailure() {
  if (!joinedBefore_) return JoinAction::kSetupPortal;
  if (failures_ < 30) failures_++;  // capped: the delay saturates long before this
  uint32_t d = kFirstDelayMs;
  for (int i = 1; i < failures_ && d < kMaxDelayMs; i++) d *= 2;
  delayMs_ = d < kMaxDelayMs ? d : kMaxDelayMs;
  return JoinAction::kRetry;
}

void JoinWatch::start() {
  handshakes_ = 0;
  missing_ = 0;
  unfit_ = 0;
  others_ = 0;
  associated_ = false;
  everAssociated_ = false;
}

void JoinWatch::onAssociated(uint32_t nowMs) {
  associatedAt_ = nowMs;
  everAssociated_ = true;
  associated_ = true;
}

void JoinWatch::onDisconnected(uint16_t reason) {
  associated_ = false;
  switch (reason) {                  // wifi_err_reason_t, ESP-IDF 5.5
    case 8:                          // ASSOC_LEAVE and
    case 36: break;                  // STA_LEAVING: our own disconnect before a retry
    case 15:                         // 4WAY_HANDSHAKE_TIMEOUT
    case 204: handshakes_++; break;  // HANDSHAKE_TIMEOUT
    case 201: missing_++; break;     // NO_AP_FOUND
    case 210:                        // NO_AP_FOUND_W_COMPATIBLE_SECURITY
    case 211: unfit_++; break;       // NO_AP_FOUND_IN_AUTHMODE_THRESHOLD
    default: others_++;
  }
}

JoinProblem JoinWatch::problem(bool hasPassword, uint32_t nowMs) const {
  if (associated_)
    return nowMs - associatedAt_ >= kAddressWaitMs ? JoinProblem::kNoAddress : JoinProblem::kUnclear;
  if (everAssociated_) return JoinProblem::kUnclear;  // joined once, so the password was right
  const uint16_t handshakes = handshakes_, missing = missing_, unfit = unfit_;
  if (unfit > 0)
    return handshakes == 0 && missing == 0 && others_ == 0 ? JoinProblem::kSecurity : JoinProblem::kUnclear;
  const uint16_t others = others_;
  if (missing > 0 && handshakes == 0 && others == 0) return JoinProblem::kNotFound;
  // One failed handshake can be a lost frame. AUTH_FAIL (202) isn't counted: a router that
  // refuses new devices causes it too.
  if (hasPassword && handshakes >= 2 && missing == 0 && handshakes > others) return JoinProblem::kPassword;
  return JoinProblem::kUnclear;
}

}  // namespace util

namespace util {

WifiStep WifiSupervisor::tick(bool connected, bool associated, uint32_t nowMs) {
  WifiStep st;
  if (associated && !associated_) associatedSince_ = nowMs;
  associated_ = associated;
  if (connected) {
    if (down_) {
      st.cameBack = true;
      st.downMs = nowMs - downSince_;
      st.attempt = attempts_;
    }
    down_ = false;
    return st;
  }
  if (!down_) {
    down_ = true;
    // An IP can disappear without disassociation (DHCP lease loss). Give the
    // still-associated station the same grace as a newly associated one.
    if (associated) associatedSince_ = nowMs;
    downSince_ = nowMs;
    delay_ = kFirstRetryMs;
    nextAt_ = nowMs + delay_;
    attempts_ = 0;
    st.wentDown = true;
    return st;
  }
  st.downMs = nowMs - downSince_;
  if (st.downMs >= kRebootAfterMs) {
    st.action = WifiAction::kReboot;
  } else if (static_cast<int32_t>(nowMs - nextAt_) >= 0) {
    if (associated && nowMs - associatedSince_ < kDhcpGraceMs) {
      st.heldForDhcp = true;  // stays due: retried as soon as the grace runs out
      return st;
    }
    st.action = WifiAction::kReconnect;
    st.attempt = ++attempts_;
    delay_ = delay_ * 2 < kMaxRetryMs ? delay_ * 2 : kMaxRetryMs;
    nextAt_ = nowMs + delay_;
  }
  return st;
}

}  // namespace util
