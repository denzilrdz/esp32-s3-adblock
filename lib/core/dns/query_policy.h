#pragma once
// Decides what to do with a valid client query before cache/upstream. Implemented by
// the application (blocklist, banned clients, pause); see src/main.cpp.

#include <cstdint>

#include "dns/local_zones.h"
#include "dns/message.h"
#include "dns/rewrite_reply.h"

namespace dns {

enum class PolicyAction : uint8_t {
  kForward,  // cache / upstream
  kBlock,    // sinkhole (EDE 15 "Blocked")
  kBan,      // client is banned: sinkhole everything (EDE 17 "Filtered")
  kPause,    // the profile of the device has no internet now: as kBlock, with kPauseTtl
  kRefuse,   // the profile of the device: the name doesn't exist
  kRewrite,  // a DNS rewrite applies: answer from the RewriteAnswer (rewrite_reply.h)
};

// Seconds a device keeps the "blocked" of a bedtime: it works again this soon after the end.
// Shorter would only bring more queries from devices that keep trying.
constexpr uint32_t kPauseTtl = 10;
// Seconds a device with limits keeps any answer at most. Else it would go on using a name for as long
// as its owner allows, hours into a bedtime. The cache keeps the real time.
constexpr uint32_t kLimitedTtl = 60;
constexpr uint32_t kAnyTtl = UINT32_MAX;

// What the profile of a device says about a name (lib/core/family).
enum class FamilyStep : uint8_t {
  kNone,     // nothing: go on as for everyone
  kPaused,   // no internet now
  kAllowed,  // a rule of the profile: the lists don't count
  kBlocked,
  kRefused,  // as kBlocked, but only "no such name" does (iCloud Private Relay)
  // Safe search, the RewriteAnswer is filled. It is a limit: a name that the lists block for everyone
  // stays blocked, but for a profile that allows it.
  kRewrite,
  kRewriteAllowed,
  kNoSafeSearch,  // blocked, as this search page has no safe version
};

struct Decision {
  PolicyAction action = PolicyAction::kForward;
  bool byProfile = false;     // the profile of the device decided on kBlock, kPause, kRefuse or kRewrite
  uint32_t maxTtl = kAnyTtl;  // for the answer, whoever gives it
};

class IQueryPolicy {
 public:
  virtual ~IQueryPolicy() = default;
  // Called from the DNS task for every valid query: must be fast and never block
  // for long (no network, no flash writes). `clientIpv4` is in network byte order.
  // `rewrite` is filled when the result is kRewrite.
  virtual Decision decide(const Query& q, uint32_t clientIpv4, RewriteAnswer& rewrite) = 0;
};

// What the policy order below needs from the application (bans, rewrites, pause,
// lists). Implemented by app::AppPolicy; every call must be fast and non-blocking.
class IPolicySources {
 public:
  virtual ~IPolicySources() = default;
  // Also notes the client as seen. `profile`: that of the device, 0 = none.
  virtual bool banned(uint32_t clientIpv4, uint8_t& profile) = 0;
  // Only for a device with a profile. `limited`: see kLimitedTtl.
  virtual FamilyStep family(const Query& /*q*/, uint8_t /*profile*/, RewriteAnswer& /*rewrite*/,
                            bool& /*limited*/) {
    return FamilyStep::kNone;
  }
  // False leaves `out` as it is: it may have the answer of safe search.
  virtual bool rewrite(const Query& q, RewriteAnswer& out) = 0;
  virtual bool blockingOn() = 0;            // false while blocking is paused
  virtual bool listed(const Query& q) = 0;  // custom allow > custom block > main list
  virtual void record(uint32_t clientIpv4, bool blocked) = 0;
};

// The policy order (ARCHITECTURE.md §5.6/§5.7), security-relevant and so tested here:
//  1. the device's own lookups (127.0.0.0/8) skip everything;
//  2. a banned client gets kBan, whatever else applies;
//  3. the profile of the device: a pause or bedtime, its rules, blocked services, safe search.
//     They hold while blocking is paused, which is meant for ads and not for a bedtime. Safe
//     search comes after 4, and doesn't open a name that the lists block, unless the profile
//     allows it: a limit never loosens anything;
//  4. DNS rewrites, also while blocking is paused, and before the lists;
//  5. the blocking pause;
//  6. the lists, unless the profile allows the name.
// `clientIpv4` is in network byte order.
inline Decision decidePolicy(IPolicySources& src, const Query& q, uint32_t clientIpv4,
                             RewriteAnswer& rewrite) {
  Decision d;
  const uint8_t* ip = reinterpret_cast<const uint8_t*>(&clientIpv4);
  if (ip[0] == 127) return d;
  uint8_t profile = 0;
  if (src.banned(clientIpv4, profile)) {
    d.action = PolicyAction::kBan;
    return d;
  }
  FamilyStep family = FamilyStep::kNone;
  if (profile) {
    bool limited = false;
    family = src.family(q, profile, rewrite, limited);
    if (limited) d.maxTtl = kLimitedTtl;
  }
  d.byProfile = family != FamilyStep::kNone && family != FamilyStep::kAllowed;
  if (family == FamilyStep::kPaused || family == FamilyStep::kBlocked || family == FamilyStep::kRefused) {
    d.action = family == FamilyStep::kPaused    ? PolicyAction::kPause
               : family == FamilyStep::kBlocked ? PolicyAction::kBlock
                                                : PolicyAction::kRefuse;
  } else if (src.rewrite(q, rewrite)) {
    d.action = PolicyAction::kRewrite;
    d.byProfile = false;
  } else if (family == FamilyStep::kNoSafeSearch) {
    d.action = PolicyAction::kBlock;
  } else if (family != FamilyStep::kAllowed && family != FamilyStep::kRewriteAllowed && src.blockingOn() &&
             src.listed(q)) {
    d.action = PolicyAction::kBlock;
    d.byProfile = false;
  } else if (d.byProfile) {
    d.action = PolicyAction::kRewrite;  // safe search
  }
  src.record(clientIpv4, d.action != PolicyAction::kForward && d.action != PolicyAction::kRewrite);
  return d;
}

// The TTL of a "blocked" answer. `configured`: the setting "blk_ttl".
inline uint32_t blockedReplyTtl(const Decision& d, uint32_t configured) {
  if (d.action == PolicyAction::kPause) return kPauseTtl;
  return configured < d.maxTtl ? configured : d.maxTtl;
}

// What to do with a valid query, before the cache and the upstreams.
struct QueryPlan : Decision {
  LocalAnswer local = LocalAnswer::kNone;  // not kNone: answer this, ignore `action`
};

// The whole decision order (ARCHITECTURE.md §5.5/§5.7):
//  1. names the device always answers itself (classifyLocal);
//  2. the policy: ban, profile, rewrite, pause, lists (decidePolicy);
//  3. what the policy would forward, but is a private-use name: answered locally. After
//     the policy, so a rewrite for nas.lan wins and a banned client stays banned.
// `rewrite` is filled when the action is kRewrite.
inline QueryPlan planQuery(IQueryPolicy& policy, const Query& q, uint32_t clientIpv4,
                           const LocalZoneOptions& opt, RewriteAnswer& rewrite) {
  QueryPlan plan;
  plan.local = classifyLocal(q.qname, q.qnameLen, opt);
  if (plan.local != LocalAnswer::kNone) return plan;
  static_cast<Decision&>(plan) = policy.decide(q, clientIpv4, rewrite);
  if (plan.action == PolicyAction::kForward) plan.local = classifyPrivateName(q, opt);
  return plan;
}

}  // namespace dns
