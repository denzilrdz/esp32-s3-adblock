// GET /metrics, GET /api/summary and the read-only key that opens them (ARCHITECTURE.md §4.6, §9):
// HTTP only; the texts are in lib/core/diag/metrics, the key in lib/core/auth/read_key.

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

// Shown in this answer and never again. A key that is in use is only replaced if the owner said so.
void Dashboard::handleKeyNew() {
  if (!guard(Access::kAuth)) return;
  if (ctx_.readKey->exists() && ctx_.server->arg("replace") != "1") {
    sendText(409, "there is a key already; a new one replaces it");
    return;
  }
  char key[auth::ReadKey::kLength + 1];
  if (!ctx_.readKey->make(*ctx_.random, key)) {
    sendText(507, "not saved: storage is full or failing");
    return;
  }
  ctx_.log->log(hal::LogLevel::kInfo, "web", "read-only key made");
  ctx_.server->sendHeader("Cache-Control", "no-store");
  ctx_.server->send(200, "application/json", String("{\"key\":\"") + key + "\"}");
}

void Dashboard::handleKeyRemove() {
  if (!guard(Access::kAuth)) return;
  if (!ctx_.readKey->remove()) {
    sendText(507, "not removed: storage is full or failing; the key still works");
    return;
  }
  ctx_.log->log(hal::LogLevel::kInfo, "web", "read-only key removed");
  sendText(200, "key removed");
}

}  // namespace web
