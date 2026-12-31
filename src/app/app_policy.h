#pragma once
// The DNS policy (order in dns::decidePolicy, tested natively): banned clients, then the
// profile of the device (it also holds while blocking is paused), then DNS rewrites (they also apply while
// blocking is paused and beat the allow/block lists), then the blocking pause and the blocklist matcher
// (custom allow > custom block > main list, parent domains). The device's own lookups skip all of it. Called
// from the DNS tasks for every valid query, so it only takes short locks.

#include "app/blocklist_manager.h"
#include "app/clients.h"
#include "app/profiles.h"
#include "app/rewrites.h"
#include "diag/why.h"
#include "dns/query_policy.h"
#include "help/list_pause.h"

namespace app {

class AppPolicy final : public dns::IQueryPolicy, private dns::IPolicySources {
 public:
  AppPolicy(ClientTable& clients, const family::ProfileStore& profiles, BlocklistManager& blocklist,
            RewriteManager& rewrites, help::HelpDesk* help)
      : clients_(clients), profiles_(profiles), blocklist_(blocklist), rewrites_(rewrites), help_(help) {}

  dns::Decision decide(const dns::Query& q, uint32_t clientIpv4, dns::RewriteAnswer& rewrite) override {
    return dns::decidePolicy(*this, q, clientIpv4, rewrite);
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

  ClientTable& clients_;
  const family::ProfileStore& profiles_;
  BlocklistManager& blocklist_;
  RewriteManager& rewrites_;
  help::HelpDesk* help_;  // null: no memory for it
};

// What AppPolicy reads, for GET /api/why (web task): the same matcher, rewrites, bans, profiles
// and pause, but nothing is counted and no client gets an entry.
class WhySources final : public diag::IWhySources {
 public:
  WhySources(ClientTable& clients, const family::ProfileStore& profiles, BlocklistManager& blocklist,
             RewriteManager& rewrites, help::HelpDesk* help)
      : clients_(clients), profiles_(profiles), blocklist_(blocklist), rewrites_(rewrites), help_(help) {}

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
  diag::WhyMatch whyListed(const dns::Query& q, blocklist::MatchTrace& trace) override {
    return blocklist_.explain(q.qname, q.qnameLen, trace);
  }

 private:
  ClientTable& clients_;
  const family::ProfileStore& profiles_;
  BlocklistManager& blocklist_;
  RewriteManager& rewrites_;
  help::HelpDesk* help_;
};

}  // namespace app
