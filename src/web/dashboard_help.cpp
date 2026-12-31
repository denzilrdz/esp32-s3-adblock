// The help page for people without the dashboard password, and its requests on the dashboard
// (ARCHITECTURE.md §5.12): HTTP only; the tables, rules, words and JSON are in lib/core/help, where
// they are tested. Which site a device asks for never goes to the logger.

#include <WiFi.h>

#include <memory>
#include <new>

#include "app/app_policy.h"
#include "help/help_page.h"
#include "help_gz.h"  // generated from web/help/ (tools/embed_page.py)
#include "web/dashboard.h"

namespace web {

namespace {

using help::Answer;
using help::Request;

struct RequestRoom {
  Request list[help::HelpDesk::kShown];
};

uint32_t visitorIp(WebServer& s) {
  return static_cast<uint32_t>(s.client().remoteIP());
}

help::Situation situationOf(const DashboardContext& ctx, uint32_t ip) {
  help::Situation s;
  clients::DeviceStore& devices = ctx.clients->devices();
  const family::ProfileStore& profiles = ctx.profiles->store();
  s.seen = devices.whoIs(ip, s.who.key);
  s.router = ip == static_cast<uint32_t>(WiFi.gatewayIP());
  s.banned = ctx.clients->isBanned(ip);
  s.noList = ctx.blocklist->health().entries == 0;
  s.everyone = !ctx.clients->blockingOn();
  const uint8_t profile = devices.profileOf(ip);
  s.mayPause = profiles.mayPauseList(profile);
  clients::DeviceView view;
  s.who.known = profile || (devices.describe(ip, view) && view.name[0]);
  char name[sizeof(view.name)];
  family::Closure now;
  if (profile && profiles.describe(profile, name, now) && now.by != family::Closure::By::kNothing) {
    s.closed = true;
    // When the internet is back, not when the pause ends in a bedtime.
    memcpy(s.until, now.thenBedtime ? now.backText : now.untilText, sizeof(s.until));
  }
  return s;
}

// The address that the device has now.
uint32_t addressOf(const DashboardContext& ctx, const clients::DeviceKey& k) {
  clients::DeviceKey byMac = k, now;
  byMac.ip = 0;
  if (k.hasMac && ctx.clients->devices().identify(byMac, now) == clients::DeviceStatus::kOk && now.ip)
    return now.ip;
  return k.ip;
}

// What holds for the name and this device, apart from pauses, bedtimes and bans.
bool explainLasting(const DashboardContext& ctx, const char* name, uint32_t ip, diag::WhyReport& r) {
  app::WhySources now(*ctx.clients, ctx.profiles->store(), *ctx.blocklist, *ctx.rewrites, ctx.help);
  help::LastingSources lasting(now);
  return diag::explain(lasting, name, ip, ctx.dns->localZones(), r);
}

}  // namespace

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
  uint64_t browser = 0;
  const bool keyed = help::parseKey(key.c_str(), key.length(), browser);
  const std::unique_ptr<RequestRoom> room(new (std::nothrow) RequestRoom());
  String body;
  if (!room ||
      !help::writeState(body, *ctx_.help, situationOf(ctx_, visitorIp(s)), keyed, browser, room->list)) {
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
  sendReply(help::setPause(*ctx_.help, situationOf(ctx_, visitorIp(s)), s.arg("on").c_str()));
}

void Dashboard::handleHelpAsk() {
  if (!guard(Access::kHelpPost)) return;
  WebServer& s = *ctx_.server;
  const String site = s.arg("d"), key = s.arg("k");
  const uint32_t ip = visitorIp(s);
  char name[rules::kMaxRuleDomain + 1];
  help::Reply r = help::ask(*ctx_.help, situationOf(ctx_, ip), site.c_str(), site.length(), key.c_str(),
                            key.length(), name);
  const std::unique_ptr<diag::WhyReport> report(name[0] ? new (std::nothrow) diag::WhyReport() : nullptr);
  if (report && explainLasting(ctx_, name, ip, *report) && !help::isBlocked(report->now))
    snprintf(r.text, sizeof(r.text), "%s", help::kAskedNotBlocked);
  sendReply(r);
}

// ---- The owner

void Dashboard::handleHelpRequests() {
  if (!guard(Access::kRead)) return;
  const std::unique_ptr<diag::WhyReport> report(new (std::nothrow) diag::WhyReport());
  const std::unique_ptr<Request> r(new (std::nothrow) Request());
  String body;
  util::CompactJson<String> j(body, 1024);
  j << "{\"on\":" << (helpOn() ? "true" : "false") << ",\"max\":" << help::HelpDesk::kMaxRequests
    << ",\"asks\":[";
  uint32_t after = 0, left;
  for (bool first = true; ctx_.help && report && r && ctx_.help->next(after, *r); first = false) {
    r->from.key.ip = addressOf(ctx_, r->from.key);
    if (!explainLasting(ctx_, r->name, r->from.key.ip, *report)) *report = diag::WhyReport{};
    if (!first) j << ",";
    help::writeRequest(j, *r, report->now);
  }
  j << "],\"paused\":[";
  size_t cursor = 0;
  clients::DeviceKey who;
  for (bool first = true; ctx_.help && ctx_.help->nextPaused(cursor, who, left); first = false) {
    who.ip = addressOf(ctx_, who);
    if (!first) j << ",";
    help::writePaused(j, who, left);
  }
  j << "]}";
  if (!report || !r || !j.ok()) {
    sendText(503, "not enough memory for the requests");
    return;
  }
  ctx_.server->sendHeader("Cache-Control", "no-store");
  ctx_.server->send(200, "application/json", body);
}

void Dashboard::handleHelpAnswer() {
  if (!guard(Access::kAuth)) return;
  WebServer& s = *ctx_.server;
  Answer a;
  if (!help::parseAnswer(s.arg("answer").c_str(), a)) {
    sendText(400, "answer must be hour, always, no or done");
    return;
  }
  const bool rule = a == Answer::kHour || a == Answer::kAlways;
  if (rule && !storageOk()) {
    sendText(507, kNoStorage);
    return;
  }
  const uint32_t id = strtoul(s.arg("id").c_str(), nullptr, 10);
  const std::unique_ptr<Request> r(new (std::nothrow) Request());
  // The name too: after a restart the ids begin again.
  if (r && (!ctx_.help || !ctx_.help->find(id, *r) || s.arg("name") != r->name)) {
    sendText(404, "this request is over: load the list again");
    return;
  }
  if (r && r->answer != Answer::kNone) {
    sendText(409, "this request has been answered already");
    return;
  }
  String msg = "answered";
  if (rule) {
    const uint32_t ip = r ? addressOf(ctx_, r->from.key) : 0;
    std::unique_ptr<diag::WhyReport> report(new (std::nothrow) diag::WhyReport());
    if (!r || !report || !explainLasting(ctx_, r->name, ip, *report)) {
      sendText(507, "not saved: not enough free memory");
      return;
    }
    const help::Reply may = help::mayAllow(r->name, report->now, ctx_.blocklist->rules(false).get());
    report.reset();
    if (may.code != 200) {
      sendReply(may);
      return;
    }
    const int code = addAllowRule(r->name, a == Answer::kHour ? help::HelpDesk::kHourMs / 1000 : 0, ip, msg);
    if (code != 200) {
      sendText(code, msg);
      return;
    }
  }
  if (!r || !ctx_.help->answer(id, a)) msg += "; the request itself is over";
  sendText(200, msg);
}

void Dashboard::handleHelpClear() {
  if (!guard(Access::kAuth)) return;
  const bool unknown = ctx_.server->arg("unknown") == "1";
  if (ctx_.help) ctx_.help->clear(unknown);
  sendText(200,
           unknown ? "the requests of devices without a name or profile are gone" : "all requests are gone");
}

}  // namespace web
