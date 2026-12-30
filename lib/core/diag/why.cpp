#include "diag/why.h"

#include <cstdio>
#include <cstring>

#include "auth/auth.h"
#include "rules/rewrites.h"
#include "util/net.h"

namespace diag {

namespace {

// Stands in for the policy in dns::planQuery() and notes which source decided.
class Probe final : public dns::IQueryPolicy, private dns::IPolicySources {
 public:
  explicit Probe(IWhySources& src) : src_(src) {}

  dns::PolicyAction decide(const dns::Query& q, uint32_t client, dns::RewriteAnswer& rewrite) override {
    askedPolicy_ = true;
    return dns::decidePolicy(*this, q, client, rewrite);
  }

  WhyVerdict run(const dns::Query& q, uint32_t client, const dns::LocalZoneOptions& zones) {
    verdict_ = WhyVerdict{};
    askedPolicy_ = askedBan_ = false;
    const dns::QueryPlan plan = dns::planQuery(*this, q, client, zones, answer_);
    if (plan.local != dns::LocalAnswer::kNone) {
      verdict_ = WhyVerdict{};
      verdict_.outcome = QueryOutcome::kLocal;
      verdict_.layer = askedPolicy_ ? WhyLayer::kPrivateName : WhyLayer::kLocalName;
      return verdict_;
    }
    switch (plan.action) {
      case dns::PolicyAction::kBan: verdict_.outcome = QueryOutcome::kBanned; break;
      case dns::PolicyAction::kBlock: verdict_.outcome = QueryOutcome::kBlocked; break;
      case dns::PolicyAction::kRewrite:  // a loop is SERVFAIL (DnsService::processRewrite)
        verdict_.outcome =
            answer_.end == dns::RewriteAnswer::End::kLoop ? QueryOutcome::kFailed : QueryOutcome::kRewritten;
        break;
      case dns::PolicyAction::kForward:
        if (!askedBan_) verdict_.layer = WhyLayer::kOwnLookup;
        break;
    }
    return verdict_;
  }

  // Leaves out what decided the last run. False if the user can't take that away.
  bool skipDecider() {
    switch (verdict_.layer) {
      case WhyLayer::kBan:
      case WhyLayer::kRewrite:
      case WhyLayer::kPaused: skip_ = verdict_.layer; return true;
      case WhyLayer::kAllowRule:
      case WhyLayer::kTimedAllow: skipAllow_ = offset_; return true;
      case WhyLayer::kBlockRule: skipBlock_ = offset_; return true;
      default: return false;
    }
  }

 private:
  bool banned(uint32_t client) override {
    askedBan_ = true;
    if (skip_ == WhyLayer::kBan || client == 0 || !src_.whyBanned(client)) return false;
    verdict_.layer = WhyLayer::kBan;
    return true;
  }
  bool rewrite(const dns::Query& q, dns::RewriteAnswer& out) override {
    if (skip_ == WhyLayer::kRewrite || !src_.whyRewrite(q, out, verdict_.rule)) return false;
    verdict_.layer = WhyLayer::kRewrite;
    return true;
  }
  bool blockingOn() override {
    if (skip_ == WhyLayer::kPaused || src_.whyBlockingOn()) return true;
    verdict_.layer = WhyLayer::kPaused;
    return false;
  }
  bool listed(const dns::Query& q) override {
    blocklist::MatchTrace trace;
    trace.skipAllow = skipAllow_;
    trace.skipBlock = skipBlock_;
    const WhyMatch m = src_.whyListed(q, trace);
    switch (trace.source) {
      case blocklist::MatchSource::kNone: return false;
      case blocklist::MatchSource::kCustomAllow:
        verdict_.layer = m.timed ? WhyLayer::kTimedAllow : WhyLayer::kAllowRule;
        verdict_.secondsLeft = m.secondsLeft;
        break;
      case blocklist::MatchSource::kCustomBlock: verdict_.layer = WhyLayer::kBlockRule; break;
      case blocklist::MatchSource::kMainList: verdict_.layer = WhyLayer::kBlocklist; break;
    }
    verdict_.removed = m.removed && trace.source != blocklist::MatchSource::kMainList;
    offset_ = trace.offset;
    snprintf(verdict_.rule, sizeof(verdict_.rule), "%s", q.qname + trace.offset);
    return m.result == blocklist::MatchResult::kBlocked;
  }
  void record(uint32_t, bool) override {}

  IWhySources& src_;
  dns::RewriteAnswer answer_;
  WhyVerdict verdict_;
  bool askedPolicy_ = false, askedBan_ = false;
  size_t offset_ = 0;
  WhyLayer skip_ = WhyLayer::kNone;
  size_t skipAllow_ = blocklist::MatchTrace::kNoRule;
  size_t skipBlock_ = blocklist::MatchTrace::kNoRule;
};

void duration(uint32_t seconds, char (&out)[24]) {
  const unsigned m = (seconds + 59) / 60;
  if (m < 60)
    snprintf(out, sizeof(out), "%u min", m);
  else if (m % 60 == 0)
    snprintf(out, sizeof(out), "%u h", m / 60);
  else
    snprintf(out, sizeof(out), "%u h %u min", m / 60, m % 60);
}

}  // namespace

const char* whyLayerName(WhyLayer l) {
  switch (l) {
    case WhyLayer::kNone: return "none";
    case WhyLayer::kOwnLookup: return "own";
    case WhyLayer::kLocalName: return "local";
    case WhyLayer::kBan: return "ban";
    case WhyLayer::kRewrite: return "rewrite";
    case WhyLayer::kPaused: return "paused";
    case WhyLayer::kAllowRule: return "allow";
    case WhyLayer::kTimedAllow: return "allow_until";
    case WhyLayer::kBlockRule: return "block";
    case WhyLayer::kBlocklist: return "blocklist";
    case WhyLayer::kPrivateName: return "private";
  }
  return "?";
}

bool whyName(const char* in, size_t len, char* out, size_t cap) {
  if (!in) return false;
  while (len && (*in == ' ' || *in == '\t' || *in == '\r' || *in == '\n')) in++, len--;
  // The start of a URL, without the query, which may follow the host directly. Longer than
  // any "https://<name>:<port>".
  char url[kWhyNameMax + 24];
  size_t n = 0;
  while (n < len && n + 1 < sizeof(url) && in[n] && !strchr("?# \t\r\n", in[n])) {
    url[n] = in[n];
    n++;
  }
  url[n] = 0;
  if (!strstr(url, "://")) return rules::normaliseName(in, len, out, cap);
  char origin[sizeof(url)];
  if (!auth::urlOrigin(url, origin, sizeof(origin))) return false;
  const char* host = strstr(origin, "://") + 3;
  return rules::normaliseName(host, strcspn(host, ":"), out, cap);
}

bool whyClient(const char* in, size_t len, uint32_t& out) {
  uint8_t a[4];
  if (!rules::parseIpv4Strict(in, len, a)) return false;
  if (!util::isPrivateIpv4(uint32_t{a[0]} << 24 | uint32_t{a[1]} << 16 | uint32_t{a[2]} << 8 | a[3]))
    return false;
  memcpy(&out, a, 4);
  return true;
}

bool explain(IWhySources& src, const char* name, uint32_t client, const dns::LocalZoneOptions& zones,
             WhyReport& out) {
  dns::Query q;
  out = WhyReport{};
  if (!dns::makeSelfQuery(name, dns::kTypeA, q) || q.qnameLen > kWhyNameMax) return false;
  memcpy(out.name, q.qname, q.qnameLen + size_t{1});
  out.client = client;
  out.rulesOff = src.whyRulesOff();
  Probe probe(src);
  out.now = probe.run(q, client, zones);
  out.hasNext = probe.skipDecider();
  if (out.hasNext) out.next = probe.run(q, client, zones);
  return true;
}

void describeAfterAllow(const WhyReport& r, char* out, size_t cap) {
  const bool paused = r.now.layer == WhyLayer::kPaused && r.hasNext;
  const WhyVerdict& v = paused ? r.next : r.now;
  if (paused) {
    const int n = snprintf(out, cap, "blocking is paused for every name; without the pause: ");
    if (n < 0 || static_cast<size_t>(n) >= cap) return;
    out += n;
    cap -= static_cast<size_t>(n);
  }
  const char* name = r.name;
  switch (v.layer) {
    case WhyLayer::kTimedAllow: {
      char time[24];
      duration(v.secondsLeft, time);
      const bool stays = !paused && r.hasNext && r.next.layer == WhyLayer::kAllowRule;
      snprintf(out, cap, "%s is allowed for %s%s%s", name, time,
               stays ? ", and after that still by the rule " : "", stays ? r.next.rule : "");
      break;
    }
    case WhyLayer::kAllowRule:
      if (v.removed)
        snprintf(out, cap, "%s is allowed by the removed rule %s", name, v.rule);
      else
        snprintf(out, cap, "%s is always allowed", name);
      break;
    case WhyLayer::kBan: {
      char client[16];
      formatClient(r.client, client);
      snprintf(out, cap, "rule set, but %s is banned: every name stays blocked for it", client);
      break;
    }
    case WhyLayer::kRewrite:
      snprintf(out, cap, "rule set, but the DNS rewrite %s still answers %s", v.rule, name);
      break;
    case WhyLayer::kLocalName:
      snprintf(out, cap, "rule set, but this device always answers %s itself", name);
      break;
    case WhyLayer::kPrivateName:
      snprintf(out, cap, "rule set, but %s is a private name: this device answers that it doesn't exist",
               name);
      break;
    case WhyLayer::kBlockRule:
    case WhyLayer::kBlocklist:  // removed again meanwhile, or no memory for the new sets yet
      snprintf(out, cap, "%s is still blocked (%s)", name, v.rule);
      break;
    case WhyLayer::kNone:
    case WhyLayer::kOwnLookup:
    case WhyLayer::kPaused: snprintf(out, cap, "%s is not blocked", name); break;
  }
}

}  // namespace diag
