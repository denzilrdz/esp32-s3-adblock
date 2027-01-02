#include "help/help_page.h"

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <string_view>

namespace help {

namespace {

using diag::WhyLayer;

constexpr const char* kStates[] = {"ready",  "on",  "everyone", "nolist", "used",   "denied",
                                   "unseen", "new", "closed",   "banned", "router", "busy"};

Reply reply(int code, const char* text) {
  Reply r;
  r.code = code;
  snprintf(r.text, sizeof(r.text), "%s", text);
  return r;
}

Reply later(const char* before, uint32_t waitS) {
  Reply r;
  r.code = 429;
  r.retryS = waitS;
  const unsigned min = (waitS + 59) / 60;
  snprintf(r.text, sizeof(r.text), "%s Try again in %u minute%s.", before, min, min == 1 ? "" : "s");
  return r;
}

// Why the device gets nothing at all, code 200: no reason.
Reply noInternet(const Situation& s) {
  if (s.router)
    return reply(403, "This page can't tell which device you use. Please tell the owner yourself.");
  if (s.banned) return reply(403, "The owner has blocked this device.");
  if (!s.closed) return Reply{};
  Reply r = reply(403, "No internet for this device now.");
  if (s.until[0]) snprintf(r.text, sizeof(r.text), "No internet for this device until %s.", s.until);
  return r;
}

template <size_t N>
bool oneOf(std::string_view s, const std::string_view (&list)[N]) {
  for (const std::string_view x : list)
    if (s == x) return true;
  return false;
}

// Endings below which everybody can have a name: a rule for one would open all of them. Only the
// better-known ones: the owner sees the name too. Hosting, storage, tunnels, then names for homes.
constexpr std::string_view kShared[] = {
    "000webhostapp.com", "appspot.com", "azureedge.net", "azurefd.net", "azurestaticapps.net",
    "azurewebsites.net", "b-cdn.net", "backblazeb2.com", "bitbucket.io", "blogspot.com", "cloudapp.net",
    "cloudfront.net", "cloudfunctions.net", "deno.dev", "digitaloceanspaces.com", "elasticbeanstalk.com",
    "firebaseapp.com", "firebaseio.com", "fly.dev", "framer.app", "github.io", "gitlab.io", "glitch.me",
    "googleusercontent.com", "herokuapp.com", "hf.space", "lovable.app", "myshopify.com", "neocities.org",
    "netlify.app", "notion.site", "ondigitalocean.app", "onrender.com", "pages.dev", "r2.dev",
    "readthedocs.io", "replit.app", "run.app", "a.run.app", "storage.googleapis.com", "streamlit.app",
    "supabase.co", "surge.sh", "trafficmanager.net", "translate.goog", "vercel.app", "wasabisys.com",
    "web.app", "webflow.io", "weebly.com", "wixsite.com", "wordpress.com", "workers.dev", "windows.net",
    "core.windows.net", "blob.core.windows.net", "web.core.windows.net", "cloudapp.azure.com",
    // tunnels
    "loca.lt", "ngrok.app", "ngrok.dev", "ngrok.io", "ngrok-free.app", "ngrok-free.dev", "trycloudflare.com",
    "ts.net",
    // names for homes
    "ddns.net", "duckdns.org", "dyndns.org", "dynu.net", "freeddns.org", "hopto.org", "myftp.org",
    "myfritz.net", "no-ip.org", "noip.me", "servebeer.com", "servehttp.com", "synology.me", "sytes.net",
    "zapto.org",
    // sold like a country's own
    "eu.org", "uk.com", "us.com", "de.com", "co.com"};
// The part for a region is shared as well: "nyc3.digitaloceanspaces.com".
constexpr std::string_view kWithRegion[] = {
    "cloudapp.azure.com", "digitaloceanspaces.com", "wasabisys.com",    "backblazeb2.com",
    "elb.amazonaws.com",  "compute.amazonaws.com",  "rds.amazonaws.com"};
constexpr std::string_view kSecond[] = {"ac",  "co",  "com", "edu", "go",  "gob", "gouv", "gov",
                                        "ltd", "mil", "ne",  "net", "nom", "or",  "org",  "plc"};

// amazonaws.com itself and its services: "s3.eu-west-1.amazonaws.com", "compute-1.amazonaws.com".
// Below them come the customers' names.
bool sharedAtAmazon(std::string_view name) {
  constexpr std::string_view kEnd = ".amazonaws.com";
  if (name == kEnd.substr(1)) return true;
  if (name.size() < kEnd.size() || name.substr(name.size() - kEnd.size()) != kEnd) return false;
  const std::string_view first = name.substr(0, name.find('.'));
  static constexpr std::string_view kServices[] = {"compute", "compute-1", "elb", "execute-api", "rds"};
  const std::string_view rest = name.substr(first.size() + 1);
  if (oneOf(first, kServices)) return true;
  // A bucket can be called "s3-...", but it has the service after it.
  return first.substr(0, 2) == "s3" && (first.size() == 2 || first[2] == '-') && rest.substr(0, 2) != "s3";
}

bool sharedEnding(std::string_view name) {
  if (oneOf(name, kShared) || sharedAtAmazon(name)) return true;
  const size_t dot = name.find('.');
  if (oneOf(name.substr(dot + 1), kWithRegion)) return true;
  return name.find('.', dot + 1) == std::string_view::npos && name.size() - dot == 3 &&
         oneOf(name.substr(0, dot), kSecond);
}

}  // namespace

const char* pauseStateName(PauseState s) {
  return kStates[static_cast<size_t>(s) % 12];
}

PauseState pauseState(HelpDesk& desk, const Situation& s, uint32_t& leftS) {
  leftS = 0;
  if (s.router) return PauseState::kRouter;
  if (s.banned) return PauseState::kBanned;
  if (s.closed) return PauseState::kClosed;
  if (s.noList) return PauseState::kNoList;
  if (s.everyone) return PauseState::kEveryone;
  if (s.seen == clients::DeviceStore::Known::kUnseen) return PauseState::kUnseen;
  if (s.seen == clients::DeviceStore::Known::kNotYet) return PauseState::kNew;
  if (!s.mayPause) return PauseState::kDenied;
  if ((leftS = desk.pausedFor(s.who.key)) != 0) return PauseState::kOn;
  switch (desk.canPause(s.who, leftS)) {
    case PauseResult::kUsedUp: return PauseState::kUsed;
    case PauseResult::kBusy: return PauseState::kBusy;
    case PauseResult::kOk: break;
  }
  return PauseState::kReady;
}

Reply setPause(HelpDesk& desk, const Situation& s, const char* on) {
  if (!desk.isOn()) return reply(403, kOffText);
  if (!strcmp(on, "0")) {
    return reply(200,
                 desk.endPause(s.who) ? "Ad blocking is on again." : "There was no pause for this device.");
  }
  if (strcmp(on, "1") != 0) return reply(400, "on must be 1 or 0");
  uint32_t left;
  switch (pauseState(desk, s, left)) {
    case PauseState::kRouter:
    case PauseState::kBanned:
    case PauseState::kClosed: return noInternet(s);
    case PauseState::kNew:
      return reply(409, "The blocker doesn't know this device yet. Try again in a moment.");
    case PauseState::kEveryone: return reply(200, "Ad blocking is already paused for everyone.");
    case PauseState::kOn: return reply(200, "Ad blocking is already paused.");
    case PauseState::kNoList: return reply(409, "No block list is loaded, so there is nothing to pause.");
    case PauseState::kUnseen:
      return reply(409, "This device doesn't use the blocker directly, so it can't pause it.");
    case PauseState::kDenied: return reply(403, "This device can't pause ad blocking. Ask the owner.");
    case PauseState::kUsed: return later("You have paused 4 times in an hour.", left);
    case PauseState::kReady:
      if (desk.pause(s.who, left) == PauseResult::kOk)
        return reply(200, "Ad blocking is paused for this device for 5 minutes.");
      break;
    case PauseState::kBusy: break;
  }
  return reply(503, "Too many devices use this page now. Try again later.");
}

Reply ask(HelpDesk& desk, const Situation& s, const char* site, size_t siteLen, const char* key,
          size_t keyLen, char (&name)[rules::kMaxRuleDomain + 1]) {
  name[0] = 0;
  if (!desk.isOn()) return reply(403, kOffText);
  const Reply no = noInternet(s);
  if (no.code != 200) return no;
  uint64_t browser;
  if (!parseKey(key, keyLen, browser)) return reply(400, "k must be 16 characters 0-9a-f");
  if (!parseSite(site, siteLen, name))
    return reply(400, "Type the whole address of the site, like example.com.");
  uint32_t wait;
  const AskResult r = desk.ask(s.who, browser, name, wait);
  if (r == AskResult::kOk) return reply(200, "Asked. The answer appears here.");
  name[0] = 0;
  if (r == AskResult::kWaiting)
    return reply(409,
                 "2 sites from this device already wait for an answer. "
                 "They may have been asked for in another browser.");
  if (r == AskResult::kTooOften) return later("You have asked 5 times in an hour.", wait);
  return reply(503, "Too many requests are waiting. Please tell the owner yourself.");
}

bool parseKey(const char* s, size_t len, uint64_t& out) {
  if (len != 16) return false;
  out = 0;
  for (size_t i = 0; i < len; i++) {
    const char c = s[i];
    if (c >= '0' && c <= '9')
      out = out << 4 | static_cast<uint64_t>(c - '0');
    else if (c >= 'a' && c <= 'f')
      out = out << 4 | static_cast<uint64_t>(c - 'a' + 10);
    else
      return false;
  }
  return true;
}

bool parseSite(const char* in, size_t len, char (&out)[rules::kMaxRuleDomain + 1]) {
  out[0] = 0;
  char name[rules::kMaxRuleDomain + 1];
  // "shop.example:8080/cart": whyName() knows ports and paths only after "://".
  const std::string_view typed(in, len);
  const size_t end = std::min(typed.find_first_of("/?#"), len);
  if (typed.substr(0, end + 2).find("://") == std::string_view::npos) {
    const size_t port = std::min(typed.find(':'), end);
    const std::string_view digits = typed.substr(port, end - port);
    if (digits.size() == 1 || digits.find_first_not_of("0123456789", 1) != std::string_view::npos)
      return false;
    len = port;
  }
  if (!diag::whyName(in, len, name, sizeof(name))) return false;
  const std::string_view n(name);
  const size_t dot = n.rfind('.');
  if (dot == std::string_view::npos) return false;
  // No top-level name has only digits: an IP address, which is never looked up.
  if (n.find_first_not_of("0123456789", dot + 1) == std::string_view::npos || sharedEnding(n)) return false;
  memcpy(out, name, n.size() + 1);
  return true;
}

bool isBlocked(const diag::WhyVerdict& v) {
  return v.outcome == diag::QueryOutcome::kBlocked || v.outcome == diag::QueryOutcome::kBanned;
}

bool isLimited(const diag::WhyVerdict& v) {
  return isBlocked(v) && (v.layer == WhyLayer::kProfileBlock || v.layer == WhyLayer::kService ||
                          v.layer == WhyLayer::kSafeSearch || v.layer == WhyLayer::kPrivateRelay);
}

bool mayLeadToBlocked(const diag::WhyVerdict& v, bool noAnswer) {
  return noAnswer && !isBlocked(v) && v.layer == WhyLayer::kNone;
}

Reply mayAllow(const char* name, const diag::WhyVerdict& v, const rules::RuleList* ownBlocks, bool noAnswer) {
  if (!ownBlocks) return reply(507, "not saved: your own block rules can't be read");
  Reply r = reply(409, "");
  if (isLimited(v)) {
    snprintf(r.text, sizeof(r.text), "The limits of %s block it. Change them, then answer: try again.",
             v.profile);
    return r;
  }
  if (isBlocked(v) && v.layer == WhyLayer::kBlockRule)
    return reply(409, "You blocked this yourself. Change it under Blocking.");
  if (isBlocked(v) && v.layer == WhyLayer::kRebind)
    return reply(409,
                 "This site points into your home network, so the blocker refuses it. If you know the "
                 "site, allow it yourself under Blocking.");
  if (isBlocked(v) && v.layer == WhyLayer::kNoAddress)
    return reply(409,
                 "The DNS provider seems to block this site: it answers without a real address. A rule here "
                 "can't change that.");
  if (!mayLeadToBlocked(v, noAnswer) && (!isBlocked(v) || v.layer != WhyLayer::kBlocklist))
    return reply(409,
                 "The blocker doesn't block this site itself, so a rule would change nothing. "
                 "Look in Activity for what the device was refused.");
  rules::Rule own;
  if (rules::goesOver(*ownBlocks, name, own))
    return rules::blocksItself(own, name)
               ? reply(409, "You blocked this yourself. Change it under Blocking.")
               : reply(409,
                       "You blocked something below this site yourself, and a rule for the site would "
                       "open it. Look under Blocking.");
  return Reply{};
}

uint32_t minutesOf(uint32_t seconds) {
  return (seconds + 59) / 60;
}

Reply mayAllow(const diag::WhyReport& r, Answer a, const rules::RuleList* ownBlocks, bool rebind) {
  const bool hourRuns = r.now.layer == WhyLayer::kTimedAllow && r.hasNext;
  const bool notForGood = rebind && r.noAnswer;
  Reply may = mayAllow(r.name, hourRuns ? r.next : r.now, ownBlocks, r.noAnswer);
  if (may.code == 200 && a == Answer::kAlways && notForGood)
    return reply(409,
                 "The blocker can't see right now where this site leads. Allow it for 1 hour, or let the "
                 "person open it again and answer then.");
  if (!hourRuns) return may;
  // Several hours for the same name: nobody sees what holds after the last one.
  const bool another = r.next.layer == WhyLayer::kTimedAllow;
  if (!another && (may.code != 200 || a == Answer::kAlways)) return may;
  if (!ownBlocks) return may;
  const uint32_t m = minutesOf(r.now.secondsLeft);
  may.code = 409;
  snprintf(may.text, sizeof(may.text), "This site is open for %u more minute%s. %s", static_cast<unsigned>(m),
           m == 1 ? "" : "s",
           another || notForGood ? "Answer when they are over."
                                 : "Always allow it, or answer when they are over.");
  return may;
}

}  // namespace help
