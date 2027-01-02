#include "diag/why.h"

#include <cstdio>
#include <cstring>
#include <initializer_list>

#include "auth/auth.h"
#include "family/services.h"
#include "rules/rewrites.h"
#include "util/net.h"

namespace diag {

namespace {

// Stands in for the policy in dns::planQuery() and notes which source decided.
class Probe final : public dns::IQueryPolicy, private dns::IPolicySources, private dns::IAnswerSources {
 public:
  explicit Probe(IWhySources& src) : src_(src) {}

  dns::Decision decide(const dns::Query& q, uint32_t client, dns::RewriteAnswer& rewrite) override {
    askedPolicy_ = true;
    client_ = client;
    return dns::decidePolicy(*this, q, client, rewrite);
  }
  bool refuses(const dns::Query& q, uint32_t client, const uint8_t* answer, size_t len,
               dns::AnswerVerdict& out) override {
    return dns::refuseAnswer(*this, q, client, answer, len, src_.whyChecks(), out);
  }

  void run(dns::Query& q, uint32_t client, const dns::LocalZoneOptions& zones, WhyVerdict& out) {
    v_ = &out;
    *v_ = WhyVerdict{};
    askedPolicy_ = askedBan_ = noAnswer_ = false;
    const dns::QueryPlan plan = dns::planQuery(*this, q, client, zones, answer_);
    if (plan.local != dns::LocalAnswer::kNone) {
      *v_ = WhyVerdict{};
      v_->outcome = QueryOutcome::kLocal;
      v_->layer = askedPolicy_ ? WhyLayer::kPrivateName : WhyLayer::kLocalName;
      return;
    }
    switch (plan.action) {
      case dns::PolicyAction::kBan: v_->outcome = QueryOutcome::kBanned; break;
      case dns::PolicyAction::kPause:
      case dns::PolicyAction::kRefuse:
      case dns::PolicyAction::kBlock: v_->outcome = QueryOutcome::kBlocked; break;
      case dns::PolicyAction::kRewrite:  // a loop is SERVFAIL (DnsService::processRewrite)
        v_->outcome =
            answer_.end == dns::RewriteAnswer::End::kLoop ? QueryOutcome::kFailed : QueryOutcome::kRewritten;
        if (plan.byProfile) {  // the lists were asked too, and don't block it
          v_->layer = WhyLayer::kSafeSearch;
          v_->rule[0] = 0;
          v_->secondsLeft = 0;
        }
        break;
      case dns::PolicyAction::kForward:
        if (askedBan_)
          lookAtAnswers(q, client);
        else
          v_->layer = WhyLayer::kOwnLookup;
        break;
    }
  }

  // Leaves out what decided the last run. False if the user can't take that away.
  bool skipDecider() {
    switch (v_->layer) {
      case WhyLayer::kBan:
      case WhyLayer::kRewrite:
      case WhyLayer::kPaused:
      case WhyLayer::kDevicePause: skip_ = v_->layer; return true;
      case WhyLayer::kAllowRule:
      case WhyLayer::kTimedAllow:
      case WhyLayer::kBlockRule:
      case WhyLayer::kProfileAllow:
      case WhyLayer::kProfileBlock: return leaveOut();
      case WhyLayer::kBedtime:
      case WhyLayer::kProfilePause: skipClosure_ = v_->closure.by; return true;
      case WhyLayer::kService: skipServices_ = true; return true;
      case WhyLayer::kSafeSearch: skipSafeSearch_ = true; return true;
      default: return false;
    }
  }
  bool noAnswer() const { return noAnswer_; }

 private:
  bool leaveOut() {  // by its name: the rule can be for the asked name and for one it leads to
    skip_ = v_->layer;
    memcpy(skipRule_, v_->rule, sizeof(skipRule_));
    return true;
  }
  // Where in `name` the rule is that is left out, if it is one of this kind.
  size_t skipped(bool kind, const char* name, size_t len) const {
    const size_t n = kind ? strlen(skipRule_) : 0;
    const bool is = n && n <= len && memcmp(name + len - n, skipRule_, n) == 0;
    return is && (n == len || name[len - n - 1] == '.') ? len - n : blocklist::MatchTrace::kNoRule;
  }

  // What the cache has for this name now. Another type can lead elsewhere.
  // `q` comes back as it was.
  void lookAtAnswers(dns::Query& q, uint32_t client) {
    if (!src_.whyChecks().any()) return;
    const WhyVerdict asked = *v_;
    noAnswer_ = true;
    heldBack_ = false;
    const uint16_t qtype = q.qtype;
    for (const uint16_t type : {dns::kTypeA, dns::kTypeAaaa, dns::kTypeHttps})
      for (const bool dnssec : {false, true}) {
        q.qtype = type;
        q.edns.present = q.edns.dnssecOk = dnssec;
        size_t len = 0;
        const uint8_t* const answer = src_.whyAnswer(q, len);
        q.qtype = qtype;
        q.edns = dns::Edns{};
        if (!answer) continue;
        noAnswer_ = false;
        if (refuses(q, client, answer, len, refused_)) {
          if (refused_.why != dns::AnswerVerdict::Why::kLeadsTo) {
            *v_ = WhyVerdict{};
            v_->layer =
                refused_.why == dns::AnswerVerdict::Why::kHome ? WhyLayer::kRebind : WhyLayer::kNoAddress;
          }
          v_->outcome = QueryOutcome::kBlocked;
          memcpy(v_->leadsTo, refused_.target, refused_.targetLen + size_t{1});
          return;
        }
      }
    *v_ = asked;
    if (!heldBack_ || asked.layer != WhyLayer::kNone) return;
    v_->layer = WhyLayer::kDevicePause;
    v_->secondsLeft = pauseLeft_;
  }
  uint8_t answerProfile(uint32_t client) override { return client != 0; }  // whyTarget() finds out which
  dns::ProfileStep answerProfileStep(uint8_t, const char* name, size_t len) override {
    *v_ = WhyVerdict{};
    family::Explained e;
    e.trace = familyTrace(name, len);
    const dns::ProfileStep step = src_.whyTarget(name, len, client_, e);
    if (step != dns::ProfileStep::kNone) noteFamily(e, name);
    return step;
  }
  dns::ListStep answerListStep(const char* name, size_t len) override {
    *v_ = WhyVerdict{};
    const blocklist::MatchSource source = noteListed(name, len);
    heldBack_ |= source == blocklist::MatchSource::kMainList && pauseLeft_;
    switch (source) {
      case blocklist::MatchSource::kNone: break;
      case blocklist::MatchSource::kCustomAllow: return dns::ListStep::kAllowed;
      case blocklist::MatchSource::kCustomBlock: return dns::ListStep::kOwnBlock;
      case blocklist::MatchSource::kMainList: return dns::ListStep::kMainList;
    }
    return dns::ListStep::kNone;
  }
  void recordRefused(uint32_t) override {}

  family::Trace familyTrace(const char* name, size_t len) const {
    family::Trace t;
    t.skipServices = skipServices_;
    t.skipSafeSearch = skipSafeSearch_;
    t.skipAllow = skipped(skip_ == WhyLayer::kProfileAllow, name, len);
    t.skipBlock = skipped(skip_ == WhyLayer::kProfileBlock, name, len);
    return t;
  }
  bool banned(uint32_t client, uint8_t& profile) override {
    askedBan_ = true;
    profile = client != 0;  // whyFamily() finds out which one
    if (skip_ == WhyLayer::kBan || client == 0 || !src_.whyBanned(client)) return false;
    v_->layer = WhyLayer::kBan;
    return true;
  }
  dns::FamilyStep family(const dns::Query& q, uint8_t, dns::RewriteAnswer& rewrite) override {
    family::Explained e;
    e.trace = familyTrace(q.qname, q.qnameLen);
    e.skip = skipClosure_;
    const dns::FamilyStep step = src_.whyFamily(q, client_, rewrite, e);
    if (step != dns::FamilyStep::kNone) noteFamily(e, q.qname);
    return step;
  }
  void noteFamily(const family::Explained& e, const char* name) {
    v_->profileId = e.id;
    snprintf(v_->profile, sizeof(v_->profile), "%s", e.profile);
    switch (e.trace.layer) {
      case family::Layer::kNone: break;
      case family::Layer::kPause:
      case family::Layer::kBedtime:
        v_->layer = e.trace.layer == family::Layer::kPause ? WhyLayer::kProfilePause : WhyLayer::kBedtime;
        v_->closure = e.closure;
        break;
      case family::Layer::kAllow:
      case family::Layer::kBlock:
        v_->layer =
            e.trace.layer == family::Layer::kAllow ? WhyLayer::kProfileAllow : WhyLayer::kProfileBlock;
        snprintf(v_->rule, sizeof(v_->rule), "%s", name + e.trace.offset);
        break;
      case family::Layer::kService: {
        v_->layer = WhyLayer::kService;
        size_t n = 0;
        for (size_t i = 0; i < family::kServiceCount && n < sizeof(v_->service); i++)
          if (e.trace.services & (1u << i))
            n += static_cast<size_t>(snprintf(v_->service + n, sizeof(v_->service) - n, "%s%s", n ? ", " : "",
                                              family::serviceName(i)));
        break;
      }
      case family::Layer::kSafeSearch: v_->layer = WhyLayer::kSafeSearch; break;
      case family::Layer::kRelay: v_->layer = WhyLayer::kPrivateRelay; break;
    }
  }
  bool rewrite(const dns::Query& q, dns::RewriteAnswer& out) override {
    char rule[kWhyRuleText] = {0};
    if (skip_ == WhyLayer::kRewrite || !src_.whyRewrite(q, out, rule)) return false;
    *v_ = WhyVerdict{};  // it also answers a name that the profile allows
    memcpy(v_->rule, rule, sizeof(rule));
    v_->layer = WhyLayer::kRewrite;
    return true;
  }
  bool blockingOn() override {
    if (skip_ == WhyLayer::kPaused || src_.whyBlockingOn()) return true;
    v_->layer = WhyLayer::kPaused;
    return false;
  }
  bool listPaused(uint32_t client, uint8_t) override {
    pauseLeft_ = skip_ == WhyLayer::kDevicePause ? 0 : src_.whyListPaused(client);
    return pauseLeft_ != 0;
  }
  bool listed(const dns::Query& q, bool rulesOnly) override {
    const blocklist::MatchSource source = noteListed(q.qname, q.qnameLen);
    if (source == blocklist::MatchSource::kNone || source == blocklist::MatchSource::kCustomAllow)
      return false;
    if (rulesOnly && source == blocklist::MatchSource::kMainList) {
      v_->layer = WhyLayer::kDevicePause;
      v_->secondsLeft = pauseLeft_;
      return false;
    }
    v_->profileId = 0;  // for everyone, also if safe search was next
    v_->profile[0] = 0;
    return true;
  }
  blocklist::MatchSource noteListed(const char* name, size_t len) {
    blocklist::MatchTrace trace;
    trace.skipAllow = skipped(skip_ == WhyLayer::kAllowRule || skip_ == WhyLayer::kTimedAllow, name, len);
    trace.skipBlock = skipped(skip_ == WhyLayer::kBlockRule, name, len);
    // A pattern isn't a part of the name: known by its text.
    const bool pattern = strchr(skipRule_, '*') != nullptr;
    if (pattern && skip_ == WhyLayer::kAllowRule) trace.skipAllowPattern = skipRule_;
    if (pattern && skip_ == WhyLayer::kBlockRule) trace.skipBlockPattern = skipRule_;
    static_assert(kWhyRuleText > blocklist::kMaxPatternText);
    trace.pattern = v_->rule;
    const WhyMatch m = src_.whyListed(name, len, trace);
    switch (trace.source) {
      case blocklist::MatchSource::kNone: return trace.source;
      case blocklist::MatchSource::kCustomAllow:
        v_->layer = m.timed ? WhyLayer::kTimedAllow : WhyLayer::kAllowRule;
        v_->secondsLeft = m.secondsLeft;
        break;
      case blocklist::MatchSource::kCustomBlock: v_->layer = WhyLayer::kBlockRule; break;
      case blocklist::MatchSource::kMainList: v_->layer = WhyLayer::kBlocklist; break;
    }
    if (trace.offset != blocklist::MatchTrace::kNoRule)
      snprintf(v_->rule, sizeof(v_->rule), "%s", name + trace.offset);
    return trace.source;
  }
  void record(uint32_t, bool) override {}

  IWhySources& src_;
  dns::RewriteAnswer answer_;
  WhyVerdict* v_ = nullptr;  // in the report: the web task's stack is small
  uint32_t client_ = 0;
  bool askedPolicy_ = false, askedBan_ = false;
  bool noAnswer_ = false;
  dns::AnswerVerdict refused_;
  uint32_t pauseLeft_ = 0;
  bool heldBack_ = false;  // the pause of the device opens a target
  WhyLayer skip_ = WhyLayer::kNone;
  char skipRule_[kWhyRuleText] = {0};
  bool skipServices_ = false, skipSafeSearch_ = false;
  family::Closure::By skipClosure_ = family::Closure::By::kNothing;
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
    case WhyLayer::kBedtime: return "bedtime";
    case WhyLayer::kProfilePause: return "profile_pause";
    case WhyLayer::kProfileAllow: return "profile_allow";
    case WhyLayer::kProfileBlock: return "profile_block";
    case WhyLayer::kService: return "service";
    case WhyLayer::kSafeSearch: return "safe_search";
    case WhyLayer::kPrivateRelay: return "private_relay";
    case WhyLayer::kDevicePause: return "device_pause";
    case WhyLayer::kRebind: return "rebind";
    case WhyLayer::kNoAddress: return "no_address";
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
  out.profilesIncomplete = src.whyProfilesIncomplete();
  out.bansIncomplete = src.whyBansIncomplete();
  Probe probe(src);
  probe.run(q, client, zones, out.now);
  out.noAnswer = probe.noAnswer();
  out.hasNext = probe.skipDecider();
  if (out.hasNext) probe.run(q, client, zones, out.next);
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
    case WhyLayer::kAllowRule: snprintf(out, cap, "%s is always allowed", name); break;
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
    case WhyLayer::kBlocklist:  // the rule has ended or was removed meanwhile
      if (v.leadsTo[0])
        snprintf(out, cap, "%s is still blocked: it leads to %s (%s)", name, v.leadsTo, v.rule);
      else
        snprintf(out, cap, "%s is still blocked (%s)", name, v.rule);
      break;
    case WhyLayer::kRebind:
      snprintf(out, cap, "%s is still blocked: it points into your home network (%s)", name, v.leadsTo);
      break;
    case WhyLayer::kNoAddress:
      snprintf(out, cap, "%s is still blocked: the DNS provider answers with %s, which is no address", name,
               v.leadsTo);
      break;
    case WhyLayer::kBedtime:
    case WhyLayer::kProfilePause: {
      char closure[64];
      family::closureText(v.closure, closure, sizeof(closure));
      snprintf(out, cap, "rule set, but %s has no internet now (%s)", v.profile, closure);
      break;
    }
    case WhyLayer::kProfileBlock:
      if (v.leadsTo[0])
        snprintf(out, cap, "rule set, but %s stays blocked for %s: it leads to %s, and its own rule is %s",
                 name, v.profile, v.leadsTo, v.rule);
      else
        snprintf(out, cap, "rule set, but %s stays blocked for %s by its own rule %s", name, v.profile,
                 v.rule);
      break;
    case WhyLayer::kService:
      if (v.leadsTo[0])
        snprintf(out, cap, "rule set, but %s stays blocked for %s: it leads to %s, which belongs to %s", name,
                 v.profile, v.leadsTo, v.service);
      else
        snprintf(out, cap, "rule set, but %s stays blocked for %s: it belongs to %s", name, v.profile,
                 v.service);
      break;
    case WhyLayer::kSafeSearch:
      if (v.outcome == QueryOutcome::kBlocked)
        snprintf(out, cap, "rule set, but %s stays blocked for %s: it has no safe search", name, v.profile);
      else
        snprintf(out, cap, "%s is not blocked; %s gets it with safe search", name, v.profile);
      break;
    case WhyLayer::kPrivateRelay:
      snprintf(out, cap,
               "rule set, but %s stays off for %s: iCloud Private Relay would get around its limits", name,
               v.profile);
      break;
    case WhyLayer::kProfileAllow: snprintf(out, cap, "%s is allowed for %s", name, v.profile); break;
    case WhyLayer::kNone:
    case WhyLayer::kOwnLookup:
    case WhyLayer::kPaused:
    case WhyLayer::kDevicePause: snprintf(out, cap, "%s is not blocked", name); break;
  }
}

}  // namespace diag
