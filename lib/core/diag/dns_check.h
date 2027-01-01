#pragma once
// "Is it working?" (ARCHITECTURE.md §5.10): the dashboard lets the browser look up a few
// one-time names, and this notes which of them reach the blocker, and from which address. Only
// lookups for an IPv4 address (type A) count; the others are answered.
//
// The names are below check.<host of the update site>. They must exist publicly, so that a
// lookup that goes around the blocker behaves like the one of a real ad name. With a reserved
// zone (.test, .internal, home.arpa) Firefox's secure DNS gets NXDOMAIN from its own server and
// then asks the blocker after all: the check would say "works" although ads get through. GitHub
// Pages has addresses for every name below <owner>.github.io.
//
// Anybody in the network can send a lookup with a forged address, so a result is a hint for
// the owner, never a permission.
//
// Thread-safe. The DNS tasks take the lock only for names that look like a check's.

#include <cstddef>
#include <cstdint>
#include <cstring>

#include "dns/message.h"
#include "hal/clock.h"
#include "hal/lock.h"
#include "hal/random.h"

namespace diag {

class DnsCheck {
 public:
  static constexpr size_t kNames = 6;      // "<id>-1.<zone>" to "<id>-6.<zone>"
  static constexpr size_t kIdLen = 12;     // a-z0-9: 62 random bits
  static constexpr size_t kMaxChecks = 4;  // one more replaces the oldest
  static constexpr uint32_t kLifeMs = 60000;
  static constexpr uint32_t kWaitMs = 6000;  // more than the 5 s many systems wait for a dead server
  static constexpr uint32_t kTtl = 10;
  static constexpr size_t kMaxZone = 71;  // "check." and a host of up to 65 characters
  using Id = char[kIdLen + 1];

  // `updateUrl`: the zone is "check." and its host. An IP address or a name without a dot has no
  // public names below it: then there is no check.
  DnsCheck(const char* updateUrl, const hal::IClock& clock, hal::IRandom& random, hal::ILock& lock);

  const char* zone() const { return zone_; }  // "" = no check in this build

  // The zone itself or a name in it. Runs for every query.
  bool inZone(const dns::Query& q) const {
    return zoneLen_ && q.qnameLen >= zoneLen_ && !memcmp(q.qname + q.qnameLen - zoneLen_, zone_, zoneLen_) &&
           (q.qnameLen == zoneLen_ || q.qname[q.qnameLen - zoneLen_ - 1] == '.');
  }
  // The reply to a query in the zone, whatever the policy says: a blocked name's for a name of
  // a current check, NXDOMAIN for all others. `client` in network byte order.
  size_t answer(const dns::Query& q, uint32_t client, bool tcp, uint8_t* out, size_t cap);

  // `client`: the address the browser's request came from. False: no check in this build.
  bool start(uint32_t client, Id& id);

  struct Result {
    struct Name {
      bool same = false;   // asked from the address that started the check
      bool other = false;  // asked from another one: a router, or the device's second address
      bool tcp = false;    // at least once
      uint32_t via = 0;    // the first other address
    } names[kNames];
    uint32_t leftMs = 0;
  };
  enum class Lookup { kOk, kUnknown, kOtherClient };  // kUnknown: also over
  Lookup result(const char* id, size_t len, uint32_t client, Result& out);

 private:
  struct Check {
    uint64_t startedMs = 0;
    uint32_t client = 0;
    char id[kIdLen] = {0};  // id[0] = 0: free
    uint8_t seen[kNames] = {0};
    uint32_t via[kNames] = {0};
  };
  Check* find(const char* id, uint64_t now);  // under the lock
  bool note(const dns::Query& q, uint32_t client, bool tcp);

  const hal::IClock& clock_;
  hal::IRandom& random_;
  hal::ILock& lock_;
  size_t zoneLen_ = 0;  // fixed since the constructor, like zone_
  char zone_[kMaxZone + 1] = {0};
  Check checks_[kMaxChecks];
};

// The answers of POST /api/check/start and GET /api/check. Return the length, 0 if it doesn't fit.
constexpr size_t kCheckJsonMax = 768;
size_t writeCheckStartJson(const DnsCheck& check, const DnsCheck::Id& id, char* out, size_t cap);
// `blocking`, `banned`: the check runs in spite of a pause or a ban, so the page has to be told.
size_t writeCheckJson(const char* id, const DnsCheck::Result& r, bool blocking, bool banned, char* out,
                      size_t cap);

}  // namespace diag
