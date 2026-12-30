// GET /api/history (ARCHITECTURE.md §4.5): HTTP only; the counters and the JSON are in
// lib/core/diag/history*, where they are tested.

#include <WiFi.h>

#include "diag/history_api.h"
#include "util/block.h"
#include "web/dashboard.h"

namespace web {

namespace {

// For util::CompactJson: one buffer in PSRAM, reserved at its largest size at once.
struct LargeText {
  util::TextBlock text{platform::kLargeMemory};
  size_t length() const { return text.size(); }
  bool reserve(size_t n) { return text.reserve(n); }
  bool concat(const char* data, size_t len) { return text.append(data, len); }
};

}  // namespace

// Names and devices, like the query log: a login is needed, nothing may cache the answer, and
// none of it goes to the logger.
void Dashboard::handleHistory() {
  if (!guard(Access::kRead)) return;
  if (!ctx_.history->available()) {
    sendText(503, "the counters are unavailable (no memory for them at boot)");
    return;
  }
  LargeText body;
  {
    const platform::LargeBuffer mem = platform::makeLargeBuffer(sizeof(diag::HistorySnapshot));
    auto* shot = reinterpret_cast<diag::HistorySnapshot*>(mem.get());  // plain data, filled in here
    const uint32_t you = static_cast<uint32_t>(ctx_.server->client().remoteIP());
    if (!shot || !ctx_.history->snapshot(*shot) ||
        !diag::writeHistoryJson(body, *shot, you, [this](uint32_t ip, clients::DeviceView& who) {
          return ctx_.clients->devices().describe(ip, who);
        })) {
      sendText(503, "not enough memory for the counters");
      return;
    }
  }
  ctx_.server->sendHeader("Cache-Control", "no-store");
  sendBody(body.text.data(), body.text.size(), "application/json", false);
}

}  // namespace web
