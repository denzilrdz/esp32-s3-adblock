#include "upstream/health.h"

namespace upstream {

const char* healthStateName(HealthState s) {
  switch (s) {
    case HealthState::kUnknown: return "unknown";
    case HealthState::kUp: return "up";
    case HealthState::kDegraded: return "degraded";
    case HealthState::kDown: return "down";
    case HealthState::kProbing: return "probing";
  }
  return "?";
}

void UpstreamHealth::onSuccess(uint32_t latencyMs) {
  state_ = HealthState::kUp;
  failures_ = 0;
  backoffMs_ = 0;
  nextProbeMs_ = 0;
  stats_.ok++;
  stats_.lastLatencyMs = latencyMs;
}

void UpstreamHealth::onSlow() {
  if (state_ != HealthState::kUnknown && state_ != HealthState::kUp) return;
  state_ = HealthState::kDegraded;
  stats_.failed++;
}

void UpstreamHealth::reset() {
  state_ = HealthState::kUnknown;
  failures_ = 0;
  backoffMs_ = 0;
  nextProbeMs_ = 0;
}

void UpstreamHealth::capBackoff(uint64_t nowMs, uint32_t maxMs) {
  if (state_ != HealthState::kDown && state_ != HealthState::kProbing) return;
  if (backoffMs_ > maxMs) backoffMs_ = maxMs;
  if (nextProbeMs_ > nowMs + maxMs) nextProbeMs_ = nowMs + maxMs;
}

void UpstreamHealth::onFailure(uint64_t nowMs, uint32_t random, bool confirmed) {
  stats_.failed++;
  failures_++;
  // Already Down (not probing): a query sent before it went down timing out now. Same
  // failure, no new evidence: keep the backoff and the next probe time.
  if (state_ == HealthState::kDown) return;
  const bool wasDown = state_ == HealthState::kProbing;
  if (!wasDown && !confirmed && failures_ < cfg_.failuresToDown) {
    state_ = HealthState::kDegraded;
    return;
  }
  if (wasDown && backoffMs_ > 0) {
    backoffMs_ = backoffMs_ >= cfg_.maxBackoffMs / 2 ? cfg_.maxBackoffMs : backoffMs_ * 2;
  } else {
    backoffMs_ = cfg_.baseBackoffMs;
  }
  // Spread probes by +/- jitterPercent so several devices don't retry in lockstep.
  const uint32_t jitter = backoffMs_ / 100 * cfg_.jitterPercent;
  const uint32_t delay = backoffMs_ - jitter + (jitter ? random % (2 * jitter + 1) : 0);
  state_ = HealthState::kDown;
  nextProbeMs_ = nowMs + delay;
}

}  // namespace upstream
