#pragma once
// A look at the answer, not only at the name (ARCHITECTURE.md §5.13): names that lead to a blocked
// one through a CNAME, and public names that point into the home network (DNS rebinding).
//
// Decided for each reply, also from the cache, and never stored: the cache has one answer for
// everybody, while rules, profiles and pauses are per device and change. Hot path: no allocation,
// one bounded walk over a message of at most Forwarder::kMaxAnswer bytes, and no lock at all for
// an answer without a CNAME or an address of the home.

#include <cstddef>
#include <cstdint>

#include "dns/message.h"

namespace dns {

struct AnswerChecks {
  bool cname = true;    // setting "cname"
  bool rebind = false;  // setting "rebind"
  bool any() const { return cname || rebind; }
};

// What the custom rules and the main list say about a name, the first that applies.
enum class ListStep : uint8_t { kNone, kAllowed, kOwnBlock, kMainList };
// The rules and blocked services of a profile alone: a bedtime, a pause and safe search are about
// what the device asks for.
enum class ProfileStep : uint8_t { kNone, kAllowed, kBlocked };

// What the check needs from the application. Nothing here counts a query or notes a device, except
// recordRefused(). `name`: lowercase, but the target of a CNAME needn't be a valid host name.
class IAnswerSources {
 public:
  virtual ~IAnswerSources() = default;
  virtual uint8_t answerProfile(uint32_t clientIpv4) = 0;  // 0 = none
  virtual ProfileStep answerProfileStep(uint8_t profile, const char* name, size_t len) = 0;
  virtual ListStep answerListStep(const char* name, size_t len) = 0;
  virtual bool blockingOn() = 0;  // as in IPolicySources, these two
  virtual bool listPaused(uint32_t clientIpv4, uint8_t profile) = 0;
  // The query was counted as answered when its name was looked at: it is a blocked one after all.
  virtual void recordRefused(uint32_t clientIpv4) = 0;
};

struct AnswerVerdict {
  enum class Why : uint8_t {
    kFine,
    kLeadsTo,    // through a CNAME to a blocked name: `target`
    kHome,       // to an address of the home network: `target`, as text
    kNoAddress,  // to 0.0.0.0 or ::, mostly since the upstream blocks it: `target`
  };
  Why why = Why::kFine;
  bool byProfile = false;  // kLeadsTo: a limit of the profile, not a rule for everyone
  uint8_t targetLen = 0;
  char target[kMaxNameText + 1] = {0};  // bytes that no host name has are a '?'
};

// CNAMEs looked at in one answer, and the length of their names together. Each costs as much as a
// query for it, a name of 124 labels the most, and anybody can make such a chain and ask for it.
// Real ones have up to 6 names of some 30 characters. What comes after the limit isn't looked at.
constexpr size_t kMaxAnswerChain = 16;
constexpr size_t kMaxChainText = 512;

// An address that is no server of the internet: RFC 1918, 169.254/16, 127/8, 0/8, 100.64/10.
bool isHomeIpv4(const uint8_t a[4]);
// ::, ::1, fc00::/7, fe80::/10, fec0::/10, and one of the above inside ::ffff:0:0/96, ::/96 or
// 64:ff9b::/96.
bool isHomeIpv6(const uint8_t a[16]);
// Names for which an address of the home is right: those that no public server has (lan, internal,
// home.arpa, local, ..., or a single label), reverse names, and plex.direct and direct.quickconnect.to,
// where the name itself says the address.
bool mayPointHome(const char* name, size_t len);

// True: refuse `answer` (without the OPT, from the cache or an upstream) to `q` for this device;
// `out` says why. In this order:
//  1. the device's own lookups (127.0.0.0/8) get everything;
//  2. so does a name that the profile of the device allows;
//  3. `cname`: the rules and services of the profile, for all targets;
//  4. a name that an allow rule for everyone names gets everything else;
//  5. `cname`: unless blocking is paused, the lists as for a query (allow > own block > main list,
//     and without the main list while the device has paused it), for all targets that the profile
//     doesn't allow;
//  6. `rebind`: an address of the home, or 0.0.0.0 or ::, which reach the device itself, in an A, AAAA, HTTPS
//  or SVCB record. Not for ads, so a
//     pause doesn't change it.
// Not for answers to a rewrite or to safe search: the owner chose those targets.
bool refuseAnswer(IAnswerSources& src, const Query& q, uint32_t clientIpv4, const uint8_t* answer, size_t len,
                  AnswerChecks checks, AnswerVerdict& out);

// The reply instead: as for a blocked name, but only a kLeadsTo gets 0.0.0.0 or ::. Browsers reach the
// device itself there, which is what the check is against. `opt.ede` stays as it is.
size_t buildRefusedReply(const Query& q, const AnswerVerdict& v, BlockedReplyOptions opt, uint8_t* out,
                         size_t cap);

}  // namespace dns
