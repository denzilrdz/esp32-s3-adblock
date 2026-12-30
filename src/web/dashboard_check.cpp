// "Is it working?" (ARCHITECTURE.md §5.10): HTTP only; the table of checks and the JSON are in
// lib/core/diag/dns_check, where they are tested.

#include "web/dashboard.h"

namespace web {

void Dashboard::handleCheckStart() {
  if (!guard(Access::kAuth)) return;
  WebServer& s = *ctx_.server;
  diag::DnsCheck::Id id;
  char body[diag::kCheckJsonMax];
  if (!ctx_.check || !ctx_.check->start(static_cast<uint32_t>(s.client().remoteIP()), id) ||
      !diag::writeCheckStartJson(*ctx_.check, id, body, sizeof(body))) {
    sendText(503, "this check is not available on this device");
    return;
  }
  s.sendHeader("Cache-Control", "no-store");
  s.send(200, "application/json", body);
}

// Only for the address that started the check: "same" would be wrong for any other.
void Dashboard::handleCheck() {
  if (!guard(Access::kRead)) return;
  WebServer& s = *ctx_.server;
  const uint32_t client = static_cast<uint32_t>(s.client().remoteIP());
  const String id = s.arg("id");
  diag::DnsCheck::Result r;
  const auto found =
      ctx_.check ? ctx_.check->result(id.c_str(), id.length(), client, r) : diag::DnsCheck::Lookup::kUnknown;
  if (found == diag::DnsCheck::Lookup::kUnknown) {
    sendText(404, "no such check, or it is over");
    return;
  }
  if (found == diag::DnsCheck::Lookup::kOtherClient) {
    sendText(409, "this check was started from another address");
    return;
  }
  char body[diag::kCheckJsonMax];
  diag::writeCheckJson(id.c_str(), r, ctx_.clients->blockingOn(), ctx_.clients->isBanned(client), body,
                       sizeof(body));
  s.sendHeader("Cache-Control", "no-store");
  s.send(200, "application/json", body);
}

}  // namespace web
