#pragma once
// Names answered locally so they never leak upstream (ARCHITECTURE.md §5.5).

#include <cstddef>

namespace dns {

enum class LocalAnswer {
  kNone,       // not local: continue with blocklist / upstream
  kLocalhost,  // 127.0.0.1 / ::1
  kNxDomain,   // answer NXDOMAIN locally
  kNoData,     // answer NOERROR without records locally
};

struct LocalZoneOptions {
  bool firefoxCanary = true;        // use-application-dns.net -> NXDOMAIN (disables Firefox DoH)
  bool icloudPrivateRelay = false;  // mask(-h2).icloud.com -> NXDOMAIN (disables Private Relay)
  // RFC 6303 reverse zones, .local and the zones of classifyPrivateName() -> NXDOMAIN
  bool privateReverse = true;
};

// Names the device always answers itself, before the policy: they can't be rewritten.
// `qname` is lowercase dotted text without a trailing dot (dns::Query::qname).
LocalAnswer classifyLocal(const char* qname, size_t len, const LocalZoneOptions& opt);

// Private-use names (lan, internal, home.arpa and everything below them): NXDOMAIN with
// opt.privateReverse, else kNone. Only for names without a DNS rewrite ("nas.lan" may
// have one), so check it after the policy: dns::planQuery() keeps that order.
LocalAnswer classifyPrivateName(const char* qname, size_t len, const LocalZoneOptions& opt);

}  // namespace dns
