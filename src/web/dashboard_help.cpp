// The help page for people without the dashboard password, and its requests on the dashboard
// (ARCHITECTURE.md §5.12): HTTP only. What a device may, what an answer opens, the words and the JSON
// are in lib/core/help, where they are tested. Which site a device asks for never goes to the logger.

#include <WiFi.h>

#include <memory>
#include <new>

#include "app/app_policy.h"
#include "help/help_service.h"
#include "help_gz.h"  // generated from web/help/ (tools/embed_page.py)
#include "web/dashboard.h"

namespace web {

namespace {

struct RequestRoom {
  help::Request list[help::HelpDesk::kShown];
};

uint32_t visitorIp(WebServer& s) {
  return static_cast<uint32_t>(s.client().remoteIP());
}

// The blocker as it is now, for one request.
struct Now {
  explicit Now(const DashboardContext& ctx)
      : why(*ctx.clients, ctx.profiles->store(), *ctx.blocklist, *ctx.rewrites, ctx.help, *ctx.dns,
            ctx.config->checks),
        blocker{ctx.clients->devices(),
                ctx.profiles->store(),
                why,
                ctx.dns->localZones(),
                static_cast<uint32_t>(WiFi.gatewayIP()),
                ctx.blocklist->health().entries != 0,
                ctx.clients->blockingOn()} {}
  app::WhySources why;
  const help::Blocker blocker;
};

}  // namespace

size_t Dashboard::helpWaiting() const {
  return ctx_.help ? help::waiting(*ctx_.help, Now(ctx_).blocker) : 0;
}

bool Dashboard::helpOn() const {
  return ctx_.help && ctx_.help->isOn() && !ctx_.passwords->mustChange();
}

void Dashboard::handleHelp() {
  const Check c = check(Access::kHelp);
  const bool off = !c.ok && c.message == help::kOffText;
  if (!off && !reply(c)) return;
  static const String csp =
      String("default-src 'none'; script-src ") + kHelpScriptSources +
      "; style-src 'unsafe-inline'; connect-src 'self'; frame-ancestors 'none'; base-uri 'none'; "
      "form-action 'none'";
  ctx_.server->sendHeader("Content-Security-Policy", csp);
  ctx_.server->sendHeader("Content-Encoding", "gzip");
  if (off)
    ctx_.server->send_P(c.code, "text/html", reinterpret_cast<const char*>(kHelpOffGz), sizeof(kHelpOffGz));
  else
    sendBody(reinterpret_cast<const char*>(kHelpGz), sizeof(kHelpGz), "text/html", true);
}

void Dashboard::handleHelpState() {
  if (!guard(Access::kHelp)) return;
  WebServer& s = *ctx_.server;
  const String key = s.arg("k");
  const std::unique_ptr<RequestRoom> room(new (std::nothrow) RequestRoom());
  String body;
  if (!room || !help::writeState(body, *ctx_.help, help::situationOf(Now(ctx_).blocker, visitorIp(s)),
                                 key.c_str(), key.length(), room->list)) {
    sendText(503, "The blocker is busy. Try again.");
    return;
  }
  s.send(200, "application/json", body);
}

void Dashboard::sendReply(const help::Reply& r) {
  if (r.retryS) ctx_.server->sendHeader("Retry-After", String(r.retryS));
  sendText(r.code, r.text);
}

void Dashboard::handleHelpPause() {
  if (!guard(Access::kHelpPost)) return;
  WebServer& s = *ctx_.server;
  sendReply(
      help::setPause(*ctx_.help, help::situationOf(Now(ctx_).blocker, visitorIp(s)), s.arg("on").c_str()));
}

void Dashboard::handleHelpAsk() {
  if (!guard(Access::kHelpPost)) return;
  WebServer& s = *ctx_.server;
  const String site = s.arg("d"), key = s.arg("k");
  sendReply(help::askFrom(*ctx_.help, Now(ctx_).blocker, visitorIp(s), site.c_str(), site.length(),
                          key.c_str(), key.length()));
}

// ---- The owner

void Dashboard::handleHelpRequests() {
  if (!guard(Access::kRead)) return;
  String body;
  if (!help::writeRequests(body, ctx_.help, helpOn(), Now(ctx_).blocker)) {
    sendText(503, "not enough memory for the requests");
    return;
  }
  ctx_.server->sendHeader("Cache-Control", "no-store");
  ctx_.server->send(200, "application/json", body);
}

void Dashboard::handleHelpAnswer() {
  if (!guard(Access::kAuth)) return;
  struct OwnRules final : help::IOwnRules {
    explicit OwnRules(Dashboard& dashboard) : d(dashboard) {}
    int storage() override {
      if (d.storageOk()) return 200;
      text = kNoStorage;
      return 507;
    }
    int completeBlocks(rules::RuleListPtr& out) override {
      rules::RuleStatus why;
      out = d.ctx_.blocklist->completeRules(false, why);
      return out ? 200 : d.ruleAnswer(why, false, true, text);
    }
    int allow(const char* name, uint32_t seconds, uint32_t ip) override {
      return d.addAllowRule(name, seconds, ip, text);
    }
    Dashboard& d;
    String text;
  } rules(*this);
  WebServer& s = *ctx_.server;
  const help::Reply r = help::answerRequest(ctx_.help, Now(ctx_).blocker, rules, s.arg("id").c_str(),
                                            s.arg("name").c_str(), s.arg("answer").c_str());
  if (r.text[0] && rules.text.length()) rules.text += "; ";
  sendText(r.code, rules.text + r.text);
}

void Dashboard::handleHelpClear() {
  if (!guard(Access::kAuth)) return;
  const bool unknown = ctx_.server->arg("unknown") == "1";
  if (ctx_.help) help::clear(*ctx_.help, Now(ctx_).blocker, unknown);
  sendText(200, unknown ? "the requests of devices without a name from you or a profile are gone"
                        : "all requests are gone");
}

}  // namespace web
