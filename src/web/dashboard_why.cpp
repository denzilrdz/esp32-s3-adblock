// "Why is this blocked?" (ARCHITECTURE.md §5.8): HTTP only; the decision, the input rules and
// the JSON are in lib/core/diag/why, where they are tested.

#include <memory>
#include <new>

#include "app/app_policy.h"
#include "diag/why.h"
#include "web/dashboard.h"

namespace web {

namespace {

bool explainNow(const DashboardContext& ctx, const String& typed, uint32_t client, diag::WhyReport& r) {
  char name[diag::kWhyNameMax + 1];
  if (!diag::whyName(typed.c_str(), typed.length(), name, sizeof(name))) return false;
  app::WhySources sources(*ctx.clients, ctx.profiles->store(), *ctx.blocklist, *ctx.rewrites, ctx.help,
                          *ctx.dns, ctx.config->checks);
  return diag::explain(sources, name, client, ctx.dns->localZones(), r);
}

}  // namespace

// Names what somebody looks at, like the query log: a login is needed, nothing may cache the
// answer, and the name never goes to the logger.
void Dashboard::handleWhy() {
  if (!guard(Access::kRead)) return;
  WebServer& s = *ctx_.server;
  const String client = s.arg("client");
  uint32_t ip = 0;
  if (s.hasArg("client") && !diag::whyClient(client.c_str(), client.length(), ip)) {
    sendText(400, "client must be an IPv4 address of your network");
    return;
  }
  // Not on the stack: explain() needs 3 KB of the web task's 8 itself.
  std::unique_ptr<diag::WhyReport> report(new (std::nothrow) diag::WhyReport());
  if (report && !explainNow(ctx_, s.arg("name"), ip, *report)) {
    sendText(400, "invalid name");
    return;
  }
  String body;
  if (!report || !diag::writeWhyJson(body, *report)) {
    sendText(503, "not enough memory for the answer");
    return;
  }
  s.sendHeader("Cache-Control", "no-store");
  s.send(200, "application/json", body);
}

String Dashboard::allowedText(const String& domain, uint32_t client) {
  char rule[rules::kMaxRuleDomain + 1];
  if (rules::normaliseRule(domain.c_str(), domain.length(), rule, sizeof(rule)) &&
      rules::isPattern(rule, strlen(rule)))
    return String();  // "*.xyz" is not about the name "xyz"
  std::unique_ptr<diag::WhyReport> report(new (std::nothrow) diag::WhyReport());
  std::unique_ptr<char[]> text(new (std::nothrow) char[diag::kWhyTextMax]);
  if (!report || !text || !explainNow(ctx_, domain, client, *report)) return String();
  diag::describeAfterAllow(*report, text.get(), diag::kWhyTextMax);
  return String(text.get());
}

}  // namespace web
