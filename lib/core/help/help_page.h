#pragma once
// What the help page may be told and tells (ARCHITECTURE.md §5.12): the rules, the words and the
// JSON around help::HelpDesk. The routes are in src/web/dashboard_help.cpp.

#include <cstddef>
#include <cstdint>

#include "clients/device_store.h"
#include "diag/why.h"
#include "help/help_desk.h"
#include "rules/rule_list.h"
#include "util/compact_json.h"

namespace help {

inline constexpr char kOffText[] = "The help page is not switched on.";
inline constexpr char kAskedNotBlocked[] =
    "Asked. The blocker doesn't block this site itself, but perhaps something that it needs.";
constexpr int kMaxBody = 512;  // of a POST: a name and a key

// The device that asks, as the blocker sees it now.
struct Situation {
  Visitor who;
  bool router = false;  // the address of the network's router
  clients::DeviceStore::Known seen = clients::DeviceStore::Known::kUnseen;  // by its lookups
  bool banned = false;                                                      // by the owner
  bool closed = false;    // no internet: its profile is paused, or a bedtime
  char until[12] = {0};   // when that ends, "" = not known
  bool noList = false;    // nothing is loaded that a pause could lift
  bool everyone = false;  // the owner has paused blocking for all
  bool mayPause = false;  // as far as its profile says
};

enum class PauseState : uint8_t {
  kReady,
  kOn,
  kEveryone,
  kNoList,
  kUsed,
  kDenied,
  kUnseen,
  kNew,
  kClosed,
  kBanned,
  kRouter,
  kBusy
};
const char* pauseStateName(PauseState s);  // "ready", "on", ...
// `leftS`: kOn, kUsed.
PauseState pauseState(HelpDesk& desk, const Situation& s, uint32_t& leftS);

struct Reply {
  int code = 200;
  uint32_t retryS = 0;   // 429
  char text[192] = {0};  // holds the longest name of a profile
};
Reply setPause(HelpDesk& desk, const Situation& s, const char* on);
// `site`, `key`: as they came. 200: `name` is the site in normal form, else "".
Reply ask(HelpDesk& desk, const Situation& s, const char* site, size_t siteLen, const char* key,
          size_t keyLen, char (&name)[rules::kMaxRuleDomain + 1]);

// 16 characters 0-9a-f, made by the page.
bool parseKey(const char* s, size_t len, uint64_t& out);
// A name or a URL, as for "Why is this blocked?", but a site: not an address, and not one of the
// better-known endings that many sites share ("co.uk", "github.io"), because a rule holds for all
// names below it. The list is short and incomplete.
// Also with a port, a path or a query behind a bare name. The page sends the ASCII form of the name.
bool parseSite(const char* in, size_t len, char (&out)[rules::kMaxRuleDomain + 1]);

// What holds for the name apart from pauses, bedtimes and bans: a site must not look open to the
// owner because the device has paused the list. diag::explain() with these sources.
class LastingSources final : public diag::IWhySources {
 public:
  explicit LastingSources(diag::IWhySources& src) : src_(src) {}
  bool whyBanned(uint32_t) override { return false; }
  dns::FamilyStep whyFamily(const dns::Query& q, uint32_t client, dns::RewriteAnswer& rewrite,
                            family::Explained& e) override {
    e.skipClosed = true;
    return src_.whyFamily(q, client, rewrite, e);
  }
  bool whyRewrite(const dns::Query& q, dns::RewriteAnswer& out, char (&rule)[diag::kWhyRuleText]) override {
    return src_.whyRewrite(q, out, rule);
  }
  bool whyBlockingOn() override { return true; }
  bool whyRulesOff() override { return src_.whyRulesOff(); }
  bool whyProfilesIncomplete() override { return src_.whyProfilesIncomplete(); }
  bool whyBansIncomplete() override { return src_.whyBansIncomplete(); }
  diag::WhyMatch whyListed(const char* name, size_t len, blocklist::MatchTrace& trace) override {
    return src_.whyListed(name, len, trace);
  }
  dns::ProfileStep whyTarget(const char* name, size_t len, uint32_t client, family::Explained& e) override {
    return src_.whyTarget(name, len, client, e);
  }
  dns::AnswerChecks whyChecks() override { return src_.whyChecks(); }
  const uint8_t* whyAnswer(const dns::Query& q, size_t& len) override { return src_.whyAnswer(q, len); }

 private:
  diag::IWhySources& src_;
};

bool isBlocked(const diag::WhyVerdict& v);
// The profile decides it, so an allow rule would change nothing.
bool isLimited(const diag::WhyVerdict& v);

// Whether "1 hour" and "always" may set an allow rule, decided when the owner answers: only for a
// name that the main list blocks now, or may block once there is an answer to look at (`noAnswer`:
// WhyReport::noAnswer), and never over a rule of the owner's, also one for a name
// below it. `v`: with LastingSources. `ownBlocks`: all of them, null is refused.
Reply mayAllow(const char* name, const diag::WhyVerdict& v, const rules::RuleList* ownBlocks,
               bool noAnswer = false);
// Nothing blocks the name itself, but where it leads isn't known now.
bool mayLeadToBlocked(const diag::WhyVerdict& v, bool noAnswer);
// The same for `a`, also while "1 hour" runs: then what holds after it decides about "always".
// `rebind` (dns::AnswerChecks) on: no "always" without an answer to look at, as the rule would also
// open an address of the home, for good.
Reply mayAllow(const diag::WhyReport& r, Answer a, const rules::RuleList* ownBlocks, bool rebind);
uint32_t minutesOf(uint32_t seconds);  // rounded up

// GET /help/state. `key`: as it came; without a valid one no request is shown.
// Changes nothing, as every website can cause it.
template <typename Buffer>
bool writeState(Buffer& out, HelpDesk& desk, const Situation& s, const char* key, size_t keyLen,
                Request (&room)[HelpDesk::kShown]) {
  uint64_t browser = 0;
  const bool keyed = parseKey(key, keyLen, browser);
  uint32_t left = 0;
  const PauseState state = pauseState(desk, s, left);
  char ip[clients::kIpText] = "";
  clients::formatIp(s.who.key.ip, ip);
  util::CompactJson<Buffer> j(out, 512);
  j << "{\"ip\":\"" << ip << "\",\"pause\":\"" << pauseStateName(state) << "\"";
  if (left) j << ",\"left\":" << left;
  if (state == PauseState::kClosed && s.until[0]) j << ",\"until\":\"" << s.until << "\"";
  j << ",\"asks\":[";
  const size_t n = keyed ? desk.requestsOf(browser, room) : 0;
  for (size_t i = 0; i < n; i++) {
    j << (i ? "," : "") << "{\"name\":" << util::JsonQuoted{room[i].name, strlen(room[i].name)}
      << ",\"state\":\"" << answerName(room[i].answer) << "\"";
    if (room[i].leftS) j << ",\"left\":" << room[i].leftS;
    j << "}";
  }
  j << "]}";
  return j.ok();
}

template <typename Buffer>
void writeDevice(util::CompactJson<Buffer>& j, const clients::DeviceKey& k) {
  char ip[clients::kIpText] = "", mac[clients::kMacText] = "";
  clients::formatIp(k.ip, ip);
  if (k.hasMac) clients::formatMac(k.mac, mac);
  j << "\"ip\":\"" << ip << "\",\"mac\":\"" << mac << "\"";
}

// One request in GET /api/help. `noAnswer`: WhyReport::noAnswer.
template <typename Buffer>
void writeRequest(util::CompactJson<Buffer>& j, const Request& r, const diag::WhyVerdict& v,
                  bool noAnswer = false) {
  j << "{\"id\":" << r.id << ",\"name\":" << util::JsonQuoted{r.name, strlen(r.name)} << ",";
  writeDevice(j, r.from.key);
  j << ",\"ago\":" << r.agoS << ",\"state\":\"" << answerName(r.answer) << "\"";
  if (r.leftS) j << ",\"left\":" << r.leftS;
  j << ",\"outcome\":\"" << diag::outcomeName(v.outcome) << "\",\"by\":\"" << diag::whyLayerName(v.layer)
    << "\"";
  if (isLimited(v)) j << ",\"limited\":true";
  if (noAnswer) j << ",\"noAnswer\":true";
  j << "}";
}

template <typename Buffer>
void writePaused(util::CompactJson<Buffer>& j, const clients::DeviceKey& who, uint32_t leftS) {
  j << "{";
  writeDevice(j, who);
  j << ",\"left\":" << leftS << "}";
}

}  // namespace help
