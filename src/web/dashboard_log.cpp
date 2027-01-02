// The query log's routes (ARCHITECTURE.md §4.4): HTTP only; parameters, filters and the
// JSON are in lib/core/diag/query_log_api, where they are tested.

#include "diag/query_log_api.h"
#include "web/dashboard.h"

namespace web {

// Browsing history: a login is needed, nothing may cache the answer, and names never go
// to the logger.
void Dashboard::handleLog() {
  if (!guard(Access::kRead)) return;
  WebServer& s = *ctx_.server;
  diag::LogQuery query;
  for (int i = 0; i < s.args(); i++) {
    const String value = s.arg(i);
    if (const char* why = diag::setLogParam(query, s.argName(i).c_str(), value.c_str(), value.length())) {
      sendText(400, why);
      return;
    }
  }
  // The device, also at the addresses it had before.
  clients::AddressTime times[diag::LogQuery::kMaxTimes];
  if (query.client) query.timeCount = ctx_.clients->devices().addresses(query.client, times);
  for (size_t i = 0; i < query.timeCount; i++)
    query.times[i] = {times[i].ip, times[i].fromMs, times[i].untilMs};
  String body;
  const bool ok = diag::writeQueryLogJson(body, *ctx_.queryLog, query, ctx_.clock->monotonicMs(), [this]() {
    if (ctx_.alive) ctx_.alive();
  });
  if (!ok) {
    sendText(503, "not enough memory for the query log");
    return;
  }
  s.sendHeader("Cache-Control", "no-store");
  sendBody(body.c_str(), body.length(), "application/json", false);
}

void Dashboard::handleLogClear() {
  if (!guard(Access::kAuth)) return;
  ctx_.history->clearLists();  // today's names and devices; the totals of hours and days stay
  if (!ctx_.queryLog->available()) {
    sendText(503, "the query log is unavailable (no memory for it at boot)");
    return;
  }
  ctx_.queryLog->clear();
  sendText(200, "query log cleared");
}

}  // namespace web
