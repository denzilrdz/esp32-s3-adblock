#pragma once
// Names answered locally so they never leak upstream (ARCHITECTURE.md §5.5).

#include <cstddef>

#include "dns/message.h"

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

// What iCloud Private Relay needs: with NXDOMAIN for these, Apple devices do without it.
bool isPrivateRelay(const char* qname, size_t len);

// Names the device always answers itself, before the policy: they can't be rewritten.
// `qname` is lowercase dotted text without a trailing dot (dns::Query::qname).
LocalAnswer classifyLocal(const char* qname, size_t len, const LocalZoneOptions& opt);

// Private-use names (lan, internal, home.arpa and everything below them): NXDOMAIN with
// opt.privateReverse, else kNone. Only for names without a DNS rewrite ("nas.lan" may
// have one), so check it after the policy: dns::planQuery() keeps that order.
// One exception, RFC 8375 §4 item 4.B: "a query for a DS record with the DO bit set MUST
// return the correct answer", so DS + DO for exactly home.arpa is kNone (forwarded). The
// public zone proves the delegation is insecure; without that proof a validating resolver
// behind this device would treat a rewrite such as nas.home.arpa as bogus.
LocalAnswer classifyPrivateName(const Query& q, const LocalZoneOptions& opt);

}  // namespace dns
