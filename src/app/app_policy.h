#pragma once
// The DNS policy (order in dns::decidePolicy, tested natively): banned clients, then the
// profile of the device (it also holds while blocking is paused), then DNS rewrites (they also apply while
// blocking is paused and beat the allow/block lists), then the blocking pause and the blocklist matcher
// (custom allow > custom block > main list, parent domains). The device's own lookups skip all of it. Called
// from the DNS tasks for every valid query, so it only takes short locks. Then dns::refuseAnswer for the
// answer.

#include <atomic>

#include "app/blocklist_manager.h"
#include "app/clients.h"
#include "app/profiles.h"
#include "app/rewrites.h"
#include "diag/why.h"
#include "dns/query_policy.h"
#include "help/list_pause.h"
#include "platform/psram.h"
#include "tasks/dns_service.h"

namespace app {

class AppPolicy final : public dns::IQueryPolicy, private dns::IPolicySources, private dns::IAnswerSources {
 public:
  AppPolicy(ClientTable& clients, const family::ProfileStore& profiles, BlocklistManager& blocklist,
            RewriteManager& rewrites, help::HelpDesk* help)
      : clients_(clients), profiles_(profiles), blocklist_(blocklist), rewrites_(rewrites), help_(help) {}

  dns::Decision decide(const dns::Query& q, uint32_t clientIpv4, dns::RewriteAnswer& rewrite) override {
    return dns::decidePolicy(*this, q, clientIpv4, rewrite);
  }
  bool refuses(const dns::Query& q, uint32_t clientIpv4, const uint8_t* answer, size_t len,
               dns::AnswerVerdict& out) override {
    dns::AnswerChecks checks;
    checks.cname = cname_.load(std::memory_order_relaxed);
    checks.rebind = rebind_.load(std::memory_order_relaxed);
    return dns::refuseAnswer(*this, q, clientIpv4, answer, len, checks, out);
  }
  // Applies to the next reply: no decision is kept anywhere.
  void setChecks(dns::AnswerChecks c) {
    cname_.store(c.cname, std::memory_order_relaxed);
    rebind_.store(c.rebind, std::memory_order_relaxed);
  }

 private:
  bool banned(uint32_t ip, uint8_t& profile) override { return clients_.checkBanned(ip, profile); }
  dns::FamilyStep family(const dns::Query& q, uint8_t profile, dns::RewriteAnswer& out) override {
    return profiles_.decide(profile, q, out);
  }
  bool rewrite(const dns::Query& q, dns::RewriteAnswer& out) override { return rewrites_.resolve(q, out); }
  bool blockingOn() override { return clients_.blockingOn(); }
  bool listPaused(uint32_t ip, uint8_t profile) override {
    return help_ && help::listPaused(*help_, clients_.devices(), profiles_, ip, profile);
  }
  bool listed(const dns::Query& q, bool rulesOnly) override {
    return blocklist_.matcher().blocks(q.qname, q.qnameLen, rulesOnly);
  }
  void record(uint32_t ip, bool blocked) override { clients_.record(ip, blocked); }

  uint8_t answerProfile(uint32_t ip) override { return clients_.devices().profileOf(ip); }
  dns::ProfileStep answerProfileStep(uint8_t profile, const char* name, size_t len) override {
    return profiles_.decideTarget(profile, name, len);
  }
  dns::ListStep answerListStep(const char* name, size_t len) override {
    return blocklist_.matcher().step(name, len);
  }
  void recordRefused(uint32_t ip) override { clients_.recordRefused(ip); }

  ClientTable& clients_;
  const family::ProfileStore& profiles_;
  BlocklistManager& blocklist_;
  RewriteManager& rewrites_;
  help::HelpDesk* help_;  // null: no memory for it
  std::atomic<bool> cname_{true}, rebind_{false};
};

// What AppPolicy reads, for GET /api/why (web task): the same matcher, rewrites, bans, profiles
// and pause, but nothing is counted and no client gets an entry.
class WhySources final : public diag::IWhySources {
 public:
  WhySources(ClientTable& clients, const family::ProfileStore& profiles, BlocklistManager& blocklist,
             RewriteManager& rewrites, help::HelpDesk* help, DnsService& dns, dns::AnswerChecks checks)
      : clients_(clients),
        profiles_(profiles),
        blocklist_(blocklist),
        rewrites_(rewrites),
        help_(help),
        dns_(dns),
        checks_(checks) {}

  bool whyBanned(uint32_t ip) override { return clients_.isBanned(ip); }
  dns::FamilyStep whyFamily(const dns::Query& q, uint32_t ip, dns::RewriteAnswer& out,
                            family::Explained& why) override {
    const uint8_t profile = clients_.devices().profileOf(ip);
    return profile ? profiles_.explain(profile, q, out, why) : dns::FamilyStep::kNone;
  }
  bool whyRewrite(const dns::Query& q, dns::RewriteAnswer& out, char (&rule)[diag::kWhyRuleText]) override {
    return rewrites_.explain(q, out, rule, sizeof(rule));
  }
  bool whyBlockingOn() override { return clients_.blockingOn(); }
  uint32_t whyListPaused(uint32_t ip) override {
    return help_
               ? help::listPaused(*help_, clients_.devices(), profiles_, ip, clients_.devices().profileOf(ip))
               : 0;
  }
  bool whyRulesOff() override { return blocklist_.ruleProblems().skipped; }
  bool whyProfilesIncomplete() override { return profiles_.incomplete(); }
  bool whyBansIncomplete() override { return clients_.devices().bansIncomplete(); }
  diag::WhyMatch whyListed(const char* name, size_t len, blocklist::MatchTrace& trace) override {
    return blocklist_.explain(name, len, trace);
  }
  dns::ProfileStep whyTarget(const char* name, size_t len, uint32_t ip, family::Explained& why) override {
    const uint8_t profile = clients_.devices().profileOf(ip);
    return profile ? profiles_.decideTarget(profile, name, len, &why) : dns::ProfileStep::kNone;
  }
  dns::AnswerChecks whyChecks() override { return checks_; }
  const uint8_t* whyAnswer(const dns::Query& q, size_t& len) override {
    constexpr size_t kRoom = upstream::Forwarder::kMaxAnswer;
    if (!answer_) answer_ = platform::makeLargeBuffer(kRoom);
    len = answer_ ? dns_.peekCache(q, answer_.get(), kRoom) : 0;
    return len ? answer_.get() : nullptr;
  }

 private:
  ClientTable& clients_;
  const family::ProfileStore& profiles_;
  BlocklistManager& blocklist_;
  RewriteManager& rewrites_;
  help::HelpDesk* help_;
  DnsService& dns_;
  dns::AnswerChecks checks_;
  platform::LargeBuffer answer_;
};

}  // namespace app
