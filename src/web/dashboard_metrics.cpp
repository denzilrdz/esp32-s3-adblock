// GET /metrics and GET /api/summary (ARCHITECTURE.md §4.6): HTTP only; the texts are in
// lib/core/diag/metrics, the read-only key that opens them is made in dashboard_keys.cpp.

#include "diag/metrics.h"
#include "web/dashboard.h"

namespace web {

void Dashboard::sendTotals(const platform::LargeBuffer& text, size_t len, const char* type) {
  if (!len) {
    sendText(503, "not enough memory for the answer");
    return;
  }
  ctx_.server->sendHeader("Cache-Control", "no-store");
  ctx_.server->sendHeader("X-Content-Type-Options", "nosniff");
  sendBody(reinterpret_cast<const char*>(text.get()), len, type, false);
}

void Dashboard::handleMetrics() {
  if (!guard(Access::kReadKey)) return;
  const platform::LargeBuffer text = platform::makeLargeBuffer(diag::kMetricsCap);
  size_t len = 0;
  if (text) {
    const app::DnsStats d = ctx_.dns->stats();
    const app::UpstreamSnapshot us = ctx_.dns->upstreams();
    diag::MetricsInput in;
    in.health = healthInput();
    in.tcp = d.tcpQueries;
    in.local = d.local;
    in.rewritten = d.rewritten;
    in.byProfile = d.limited;
    in.invalid = d.errors;
    in.stale = d.stale;
    in.sendFailed = d.sendFailed;
    in.upstreams = us.status;
    in.upstreamCount = us.count;
    len = diag::writeMetrics(in, ctx_.version, ctx_.health ? ctx_.health->build : "",
                             reinterpret_cast<char*>(text.get()), diag::kMetricsCap);
  }
  sendTotals(text, len, "text/plain; version=0.0.4; charset=utf-8");
}

void Dashboard::handleSummary() {
  if (!guard(Access::kReadKey)) return;
  const platform::LargeBuffer text = platform::makeLargeBuffer(diag::kSummaryCap);
  size_t len = 0;
  if (text) {
    diag::HourTotals today;
    const bool known = ctx_.history->today(today);
    len = diag::writeSummaryJson(healthInput(), known ? &today : nullptr, ctx_.version,
                                 reinterpret_cast<char*>(text.get()), diag::kSummaryCap);
  }
  sendTotals(text, len, "application/json");
}

}  // namespace web
