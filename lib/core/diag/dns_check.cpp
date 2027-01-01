#include "diag/dns_check.h"

#include <cstdarg>
#include <cstdio>

#include "auth/auth.h"

namespace diag {

namespace {

// Bits of Check::seen.
constexpr uint8_t kSame = 1, kOther = 2, kTcp = 4;

constexpr char kIdChars[] = "abcdefghijklmnopqrstuvwxyz0123456789";

bool isLoopback(uint32_t ipv4) {
  return reinterpret_cast<const uint8_t*>(&ipv4)[0] == 127;
}

struct Guard {
  explicit Guard(hal::ILock& l) : lock(l) { lock.lock(); }
  ~Guard() { lock.unlock(); }
  hal::ILock& lock;
};

// snprintf() into a caller's buffer, one piece after the other.
class Text {
 public:
  Text(char* out, size_t cap) : out_(out), cap_(cap) {}
  __attribute__((format(printf, 2, 3))) void add(const char* fmt, ...) {
    if (!ok_) return;
    va_list args;
    va_start(args, fmt);
    const int n = vsnprintf(out_ + len_, cap_ - len_, fmt, args);
    va_end(args);
    ok_ = n >= 0 && static_cast<size_t>(n) < cap_ - len_;
    if (ok_) len_ += static_cast<size_t>(n);
  }
  size_t length() const { return ok_ ? len_ : 0; }

 private:
  char* out_;
  size_t cap_, len_ = 0;
  bool ok_ = true;
};

}  // namespace

DnsCheck::DnsCheck(const char* updateUrl, const hal::IClock& clock, hal::IRandom& random, hal::ILock& lock)
    : clock_(clock), random_(random), lock_(lock) {
  char origin[96];  // "https://host:port", checked and in lower case
  if (!auth::urlOrigin(updateUrl, origin, sizeof(origin))) return;
  const char* host = strstr(origin, "://") + 3;
  const size_t len = strcspn(host, ":");
  const char* dot = nullptr;  // the last one
  for (size_t i = 0; i < len; i++)
    if (host[i] == '.') dot = host + i;
  // The last label of a public name starts with a letter; an IPv4 address's doesn't.
  if (!dot || dot == host || dot[1] < 'a' || dot[1] > 'z') return;
  const int n = snprintf(zone_, sizeof(zone_), "check.%.*s", static_cast<int>(len), host);
  if (n > 0 && static_cast<size_t>(n) < sizeof(zone_))
    zoneLen_ = static_cast<size_t>(n);
  else
    zone_[0] = 0;
}

DnsCheck::Check* DnsCheck::find(const char* id, uint64_t now) {
  for (Check& c : checks_)
    if (c.id[0] && now - c.startedMs < kLifeMs && !memcmp(c.id, id, kIdLen)) return &c;
  return nullptr;
}

bool DnsCheck::note(const dns::Query& q, uint32_t client, bool tcp) {
  // "<id>-<n>." and the zone.
  if (q.qnameLen != kIdLen + 3 + zoneLen_ || q.qname[kIdLen] != '-' || q.qname[kIdLen + 2] != '.')
    return false;
  const size_t n = static_cast<size_t>(q.qname[kIdLen + 1] - '1');  // '0' becomes huge
  if (n >= kNames) return false;
  Guard g(lock_);
  Check* c = find(q.qname, clock_.monotonicMs());
  if (!c) return false;
  if (isLoopback(client)) return true;  // the board itself
  // A browser with an IPv4 address (it opened this dashboard) always asks for A, but may send
  // AAAA and HTTPS to another server. One lookup per name, or two servers look like one.
  if (q.qtype != dns::kTypeA) return true;
  if (client != c->client && !(c->seen[n] & kOther)) c->via[n] = client;
  c->seen[n] = static_cast<uint8_t>(c->seen[n] | (client == c->client ? kSame : kOther) | (tcp ? kTcp : 0));
  return true;
}

size_t DnsCheck::answer(const dns::Query& q, uint32_t client, bool tcp, uint8_t* out, size_t cap) {
  if (!note(q, client, tcp)) return dns::buildNegativeReply(q, dns::Rcode::kNxDomain, kTtl, out, cap);
  // An address, not NXDOMAIN: after that some systems try the name with a search suffix.
  dns::BlockedReplyOptions opt;
  opt.ttl = kTtl;
  opt.ede = dns::kEdeNone;
  return dns::buildBlockedReply(q, opt, out, cap);
}

bool DnsCheck::start(uint32_t client, Id& id) {
  if (!zoneLen_) return false;
  Check fresh;
  fresh.client = client;
  for (char& ch : fresh.id) ch = kIdChars[random_.uniform(sizeof(kIdChars) - 1)];
  memcpy(id, fresh.id, kIdLen);
  id[kIdLen] = 0;
  Guard g(lock_);
  fresh.startedMs = clock_.monotonicMs();
  Check* slot = &checks_[0];
  for (Check& c : checks_)
    if (c.startedMs < slot->startedMs) slot = &c;  // the oldest; 0 = never used
  *slot = fresh;
  return true;
}

DnsCheck::Lookup DnsCheck::result(const char* id, size_t len, uint32_t client, Result& out) {
  if (len != kIdLen) return Lookup::kUnknown;
  uint64_t now;
  Check c;
  {
    Guard g(lock_);
    now = clock_.monotonicMs();
    const Check* found = find(id, now);
    if (!found) return Lookup::kUnknown;
    c = *found;
  }
  if (c.client != client) return Lookup::kOtherClient;
  for (size_t i = 0; i < kNames; i++) {
    out.names[i].same = c.seen[i] & kSame;
    out.names[i].other = c.seen[i] & kOther;
    out.names[i].tcp = c.seen[i] & kTcp;
    out.names[i].via = c.via[i];
  }
  out.leftMs = static_cast<uint32_t>(kLifeMs - (now - c.startedMs));
  return Lookup::kOk;
}

size_t writeCheckStartJson(const DnsCheck& check, const DnsCheck::Id& id, char* out, size_t cap) {
  Text t(out, cap);
  t.add("{\"id\":\"%s\",\"names\":[", id);
  for (size_t n = 1; n <= DnsCheck::kNames; n++)
    t.add("%s\"%s-%u.%s\"", n > 1 ? "," : "", id, static_cast<unsigned>(n), check.zone());
  t.add("],\"waitMs\":%lu}", static_cast<unsigned long>(DnsCheck::kWaitMs));
  return t.length();
}

size_t writeCheckJson(const char* id, const DnsCheck::Result& r, bool blocking, bool banned, char* out,
                      size_t cap) {
  unsigned same = 0, other = 0, tcp = 0;
  for (const auto& n : r.names) {
    same += n.same;
    other += !n.same && n.other;
    tcp += n.tcp;
  }
  Text t(out, cap);
  t.add("{\"id\":\"%s\",\"asked\":%u,\"seen\":%u,\"same\":%u,\"other\":%u,\"tcp\":%u,\"names\":[", id,
        static_cast<unsigned>(DnsCheck::kNames), same + other, same, other, tcp);
  for (size_t i = 0; i < DnsCheck::kNames; i++) {
    const auto& n = r.names[i];
    t.add("%s\"%s\"", i ? "," : "", n.same ? (n.other ? "both" : "same") : (n.other ? "other" : "none"));
  }
  t.add("],\"via\":[");
  bool first = true;
  for (size_t i = 0; i < DnsCheck::kNames; i++) {
    bool skip = !r.names[i].other;
    for (size_t k = 0; k < i; k++) skip |= r.names[k].other && r.names[k].via == r.names[i].via;
    if (skip) continue;
    const uint8_t* b = reinterpret_cast<const uint8_t*>(&r.names[i].via);
    t.add("%s\"%u.%u.%u.%u\"", first ? "" : ",", b[0], b[1], b[2], b[3]);
    first = false;
  }
  t.add("],\"leftMs\":%lu,\"blocking\":%s,\"banned\":%s}", static_cast<unsigned long>(r.leftMs),
        blocking ? "true" : "false", banned ? "true" : "false");
  return t.length();
}

}  // namespace diag
