#pragma once
// GET /api/why (ARCHITECTURE.md §5.8): what the board does with a name now, which rule
// decides that, and what would decide without it.
//
// The order is not written down here a second time: explain() runs dns::planQuery(), the
// code every query goes through, on sources that take notes, and once more with the deciding
// rule left out. Portable, so that tests can compare it with real queries. Runs in the web
// task: it counts nothing, sends nothing and leaves no record in the query log.

#include <cstddef>
#include <cstdint>

#include "blocklist/matcher.h"
#include "diag/query_log.h"
#include "diag/query_log_api.h"
#include "dns/local_zones.h"
#include "dns/query_policy.h"
#include "rules/rule_domain.h"
#include "util/compact_json.h"

namespace diag {

enum class WhyLayer : uint8_t {
  kNone,         // nothing applies: forwarded
  kOwnLookup,    // the device's own lookups (127.0.0.0/8) skip every rule
  kLocalName,    // always answered by the device (dns::classifyLocal)
  kBan,          // the device that asks is banned
  kRewrite,      // a DNS rewrite
  kPaused,       // blocking is paused
  kAllowRule,    // custom allow rule
  kTimedAllow,   // the same for a while
  kBlockRule,    // custom block rule
  kBlocklist,    // the main list
  kPrivateName,  // nothing above applies to a .lan, .internal or home.arpa name
};
constexpr int kWhyLayers = 11;
const char* whyLayerName(WhyLayer l);  // as in the answer: "none", "own", "local", ...

constexpr size_t kWhyNameMax = rules::kMaxRuleDomain;
constexpr size_t kWhyRuleText = kWhyNameMax + 3;  // with "*." of a rewrite

struct WhyMatch {
  blocklist::MatchResult result = blocklist::MatchResult::kNone;
  bool timed = false;  // an allow rule with an end
  uint32_t secondsLeft = 0;
  bool removed = false;  // a custom rule that is gone, but the matcher still has it
};

// What dns::IPolicySources reads, without its counters.
class IWhySources {
 public:
  virtual ~IWhySources() = default;
  virtual bool whyBanned(uint32_t clientIpv4) = 0;
  virtual bool whyRewrite(const dns::Query& q, dns::RewriteAnswer& out, char (&rule)[kWhyRuleText]) = 0;
  virtual bool whyBlockingOn() = 0;
  virtual bool whyRulesOff() = 0;  // rules::RuleProblems::skipped
  virtual WhyMatch whyListed(const dns::Query& q, blocklist::MatchTrace& trace) = 0;
};

struct WhyVerdict {
  QueryOutcome outcome = QueryOutcome::kForwarded;  // kForwarded: from the cache or upstream
  WhyLayer layer = WhyLayer::kNone;
  char rule[kWhyRuleText] = {0};  // the name in the rule or list that matched, or ""
  uint32_t secondsLeft = 0;       // kTimedAllow
  bool removed = false;           // kAllowRule, kBlockRule: gone, no memory yet to apply that
};

struct WhyReport {
  char name[kWhyNameMax + 1] = {0};
  uint32_t client = 0;    // network byte order, 0 = none given
  bool rulesOff = false;  // no custom rule applies, though there are some on flash
  WhyVerdict now;
  // Without the deciding custom rule, ban, rewrite or pause. Not for what the user can't
  // take away.
  bool hasNext = false;
  WhyVerdict next;
};

// What the user typed: a name in any form that a rule may have, "localhost", or a URL.
bool whyName(const char* in, size_t len, char* out, size_t cap);
// An IPv4 address that the DNS service answers (LAN or loopback).
bool whyClient(const char* in, size_t len, uint32_t& out);

// `client` 0: a device that isn't banned. False if no query can ask for `name`.
bool explain(IWhySources& src, const char* name, uint32_t client, const dns::LocalZoneOptions& zones,
             WhyReport& out);

// One line for the user who has just allowed the name, also when that doesn't help.
constexpr size_t kWhyTextMax = 3 * kWhyRuleText + 160;
void describeAfterAllow(const WhyReport& r, char* out, size_t cap);

template <typename Buffer>
void writeWhyVerdict(util::CompactJson<Buffer>& j, const WhyVerdict& v) {
  j << "\"outcome\":\"" << outcomeName(v.outcome) << "\",\"by\":\"" << whyLayerName(v.layer) << "\"";
  if (v.rule[0]) j << ",\"rule\":" << util::JsonQuoted{v.rule, strlen(v.rule)};
  if (v.layer == WhyLayer::kTimedAllow) j << ",\"secondsLeft\":" << v.secondsLeft;
  if (v.removed) j << ",\"removed\":true";
}

// False if the buffer could not grow.
template <typename Buffer>
bool writeWhyJson(Buffer& out, const WhyReport& r) {
  util::CompactJson<Buffer> j(out, 512);
  char client[16];
  formatClient(r.client, client);
  j << "{\"name\":" << util::JsonQuoted{r.name, strlen(r.name)} << ",\"client\":\"" << client << "\",";
  if (r.rulesOff) j << "\"rulesOff\":true,";
  writeWhyVerdict(j, r.now);
  j << ",\"next\":";
  if (r.hasNext) {
    j << "{";
    writeWhyVerdict(j, r.next);
    j << "}}";
  } else {
    j << "null}";
  }
  return j.ok();
}

}  // namespace diag
