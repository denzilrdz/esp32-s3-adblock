#include "help/help_service.h"

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <new>

namespace help {

Situation situationOf(const Blocker& b, uint32_t ip) {
  Situation s;
  s.seen = b.devices.whoIs(ip, s.who.key);
  s.router = ip == b.router;
  s.banned = b.devices.isBanned(ip);
  s.noList = !b.listLoaded;
  s.everyone = !b.blockingOn;
  const uint8_t profile = b.devices.profileOf(ip);
  s.mayPause = b.profiles.mayPauseList(profile);
  clients::DeviceView view;
  s.who.known = profile || (b.devices.describe(ip, view) && view.name[0]);
  char name[sizeof(view.name)];
  family::Closure now;
  if (profile && b.profiles.describe(profile, name, now) && now.by != family::Closure::By::kNothing) {
    s.closed = true;
    // When the internet is back, not when the pause ends in a bedtime.
    static_assert(sizeof(s.until) == sizeof(now.untilText) && sizeof(s.until) == sizeof(now.backText));
    memcpy(s.until, now.thenBedtime ? now.backText : now.untilText, sizeof(s.until));
  }
  return s;
}

uint32_t addressOf(const Blocker& b, const clients::DeviceKey& k) {
  clients::DeviceKey byMac = k, now;
  byMac.ip = 0;
  if (k.hasMac && b.devices.identify(byMac, now) == clients::DeviceStatus::kOk && now.ip) return now.ip;
  return k.ip;
}

bool explainLasting(const Blocker& b, const char* name, uint32_t ip, diag::WhyReport& out) {
  LastingSources lasting(b.why);
  return diag::explain(lasting, name, ip, b.zones, out);
}

void refreshKnown(HelpDesk& desk, const Blocker& b) {
  Visitor v;
  for (size_t cursor = 0; desk.nextVisitor(cursor, v);) {
    const uint32_t ip = addressOf(b, v.key);
    clients::DeviceView now;
    const uint8_t profile = b.devices.profileOf(ip);
    // Gone, or another device has its address, or nobody knows whether it is the same: without a MAC then,
    // with one now. Nothing new about this one.
    if (!b.devices.describe(ip, now) || now.key.hasMac != v.key.hasMac ||
        (v.key.hasMac && memcmp(now.key.mac, v.key.mac, sizeof(v.key.mac)) != 0))
      continue;
    const bool known = profile || now.name[0];
    if (known != v.known) desk.setKnown(v.key, known);
  }
}

size_t waiting(HelpDesk& desk, const Blocker& b) {
  refreshKnown(desk, b);
  return desk.waiting();
}

void clear(HelpDesk& desk, const Blocker& b, bool onlyUnknown) {
  refreshKnown(desk, b);
  desk.clear(onlyUnknown);
}

Reply askFrom(HelpDesk& desk, const Blocker& b, uint32_t ip, const char* site, size_t siteLen,
              const char* key, size_t keyLen) {
  char name[rules::kMaxRuleDomain + 1];
  Reply r = ask(desk, situationOf(b, ip), site, siteLen, key, keyLen, name);
  if (r.code != 200) return r;
  const std::unique_ptr<diag::WhyReport> report(new (std::nothrow) diag::WhyReport());
  if (!report || !explainLasting(b, name, ip, *report) || isBlocked(report->now) ||
      mayLeadToBlocked(report->now, report->noAnswer))
    return r;
  if (report->now.layer == diag::WhyLayer::kTimedAllow) {
    const uint32_t m = minutesOf(report->now.secondsLeft);
    snprintf(r.text, sizeof(r.text), "Asked. The site is open for %u more minute%s.",
             static_cast<unsigned>(m), m == 1 ? "" : "s");
  } else {
    snprintf(r.text, sizeof(r.text), "%s", kAskedNotBlocked);
  }
  return r;
}

Reply answerRequest(HelpDesk* desk, const Blocker& b, IOwnRules& rules, const char* id, const char* name,
                    const char* answer) {
  const auto reply = [](int code, const char* text = "") {
    Reply r;
    r.code = code;
    snprintf(r.text, sizeof(r.text), "%s", text);
    return r;
  };
  Answer a;
  if (!parseAnswer(answer, a)) return reply(400, "answer must be hour, always, no or done");
  const bool rule = a == Answer::kHour || a == Answer::kAlways;
  int code = rule ? rules.storage() : 200;
  if (code != 200) return reply(code);
  const auto number = static_cast<uint32_t>(strtoul(id, nullptr, 10));
  if (desk) refreshKnown(*desk, b);
  Request r;
  // The name too: after a restart the ids begin again.
  if (!desk || !desk->find(number, r) || strcmp(name, r.name) != 0)
    return reply(404, "this request is over: load the list again");
  if (r.answer != Answer::kNone) return reply(409, "this request has been answered already");
  if (!rule) return desk->answer(number, a) ? reply(200, "answered") : reply(404, "this request is over");

  // Before anything is looked at: after a failed start the rules are on flash and off, and the allow
  // rule would bring them back with itself on top.
  rules::RuleListPtr blocks;
  code = rules.completeBlocks(blocks);
  if (code != 200) return reply(code);
  const uint32_t ip = addressOf(b, r.from.key);
  {
    const std::unique_ptr<diag::WhyReport> report(new (std::nothrow) diag::WhyReport());
    if (!report || !explainLasting(b, r.name, ip, *report))
      return reply(507, "not saved: not enough free memory");
    const Reply may = mayAllow(*report, a, blocks.get(), b.why.whyChecks().rebind);
    if (may.code != 200) return may;
  }
  code = rules.allow(r.name, a == Answer::kHour ? HelpDesk::kHourMs / 1000 : 0, ip);
  if (code != 200) return reply(code);
  return desk->answer(number, a) ? reply(200) : reply(200, "the request itself is over");
}

}  // namespace help
