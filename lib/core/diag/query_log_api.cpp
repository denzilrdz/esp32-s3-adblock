#include "diag/query_log_api.h"

#include <cstdio>
#include <cstring>

#include "rules/rewrites.h"

namespace diag {

namespace {

bool parseU32(const char* s, size_t len, uint32_t& out) {
  if (len == 0 || len > 10) return false;
  uint64_t v = 0;
  for (size_t i = 0; i < len; i++) {
    if (s[i] < '0' || s[i] > '9') return false;
    v = v * 10 + static_cast<uint64_t>(s[i] - '0');
  }
  if (v > UINT32_MAX) return false;
  out = static_cast<uint32_t>(v);
  return true;
}

}  // namespace

const char* setLogParam(LogQuery& q, const char* key, const char* value, size_t len) {
  if (strcmp(key, "since") == 0) {
    q.hasSince = true;
    return parseU32(value, len, q.since) ? nullptr : "since must be a sequence number";
  }
  if (strcmp(key, "before") == 0) {
    q.hasBefore = true;
    return parseU32(value, len, q.before) ? nullptr : "before must be a sequence number";
  }
  if (strcmp(key, "limit") == 0) {
    const bool ok = parseU32(value, len, q.limit) && q.limit >= 1 && q.limit <= LogQuery::kMaxLimit;
    return ok ? nullptr : "limit must be 1 to 100";
  }
  if (strcmp(key, "client") == 0) {
    uint8_t ip[4];
    if (!rules::parseIpv4Strict(value, len, ip)) return "client must be an IPv4 address";
    memcpy(&q.client, ip, 4);
    return q.client ? nullptr : "client must be an IPv4 address";
  }
  if (strcmp(key, "outcome") == 0) {
    q.hasOutcome = true;
    return parseOutcome(value, len, q.outcome)
               ? nullptr
               : "outcome must be blocked, banned, rewritten, local, cached, forwarded or failed";
  }
  if (strcmp(key, "q") == 0) {
    if (len > dns::kMaxNameText) return "q is too long";
    for (size_t i = 0; i < len; i++) {
      const char c = value[i];
      if (c < 0x20 || c > 0x7E) return "q must be plain ASCII";
      q.text[i] = c >= 'A' && c <= 'Z' ? static_cast<char>(c + ('a' - 'A')) : c;
    }
    q.text[len] = 0;
    return nullptr;
  }
  return "unknown parameter (use since, before, client, q, outcome, limit)";
}

bool matches(const LogQuery& q, const QueryRecord& r) {
  if (q.hasBefore && !seqAfter(q.before, r.seq)) return false;
  bool asked = !q.client || (!q.timeCount && q.client == r.client);
  for (size_t i = 0; i < q.timeCount && !asked; i++) {
    const LogQuery::Time& t = q.times[i];
    asked = t.ip == r.client && r.atMs >= t.fromMs && r.atMs < t.untilMs;
  }
  if (!asked) return false;
  if (q.hasOutcome && q.outcome != r.outcome) return false;
  return !q.text[0] || strstr(r.name, q.text) || strstr(r.target, q.text);
}

void formatClient(uint32_t client, char (&out)[16]) {
  out[0] = 0;
  uint8_t a[4];
  memcpy(a, &client, 4);
  if (!a[0]) return;
  snprintf(out, sizeof(out), "%u.%u.%u.%u", a[0], a[1], a[2], a[3]);
}

}  // namespace diag
