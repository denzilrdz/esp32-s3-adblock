#pragma once
// GET /api/log: request parameters and the JSON answer. Portable, so that the paging,
// the filters and the bounds are tested natively; src/web/dashboard_log.cpp only adds
// HTTP. Runs in the web task, never in the DNS tasks.

#include <cstddef>
#include <cstdint>

#include "diag/query_log.h"
#include "util/compact_json.h"

namespace diag {

struct LogQuery {
  static constexpr uint32_t kMaxLimit = 100;

  uint32_t limit = 50;
  bool hasSince = false, hasBefore = false, hasOutcome = false;
  uint32_t since = 0;   // only records after this sequence number
  uint32_t before = 0;  // only records before it (the last one of the previous page)
  uint32_t client = 0;  // network byte order, 0 = any
  // The addresses its device had and when, instead of `client` alone (set by the caller).
  struct Time {
    uint32_t ip;
    uint64_t fromMs, untilMs;  // [from, until), as QueryRecord::atMs
  };
  static constexpr size_t kMaxTimes = 8;
  Time times[kMaxTimes] = {};
  size_t timeCount = 0;
  QueryOutcome outcome = QueryOutcome::kBlocked;
  char text[dns::kMaxNameText + 1] = {0};  // part of the name or of where it leads, lowercase
};

// Sets one URL parameter. Returns null, or why it was refused (a message for the client).
const char* setLogParam(LogQuery& q, const char* key, const char* value, size_t len);

// Sequence numbers wrap, so they compare by distance.
inline bool seqAfter(uint32_t a, uint32_t b) {
  return static_cast<int32_t>(a - b) > 0;
}

// The filters other than `since`.
bool matches(const LogQuery& q, const QueryRecord& r);

void formatClient(uint32_t client, char (&out)[16]);  // "" when not recorded, or a stand-in (0.x)

// Writes the answer, newest record first. One pass over the ring at most, one record
// copied per lock; `alive` is called every kAliveEvery records. The size is bounded by
// q.limit. False if the buffer could not grow.
constexpr uint32_t kAliveEvery = 64;

template <typename Buffer, typename Alive>
bool writeQueryLogJson(Buffer& out, QueryLog& log, const LogQuery& q, uint64_t nowMs, Alive alive) {
  QueryLog::Cursor cursor;
  const QueryLogInfo info = log.open(cursor);
  util::CompactJson<Buffer> j(out, 1024);
  j << "{\"level\":\"" << queryLogLevelName(info.level)
    << "\",\"available\":" << (info.available ? "true" : "false") << ",\"newest\":" << info.newest
    << ",\"reset\":" << info.reset << ",\"records\":[";
  QueryRecord r;
  uint32_t scanned = 0, written = 0;
  bool more = false;
  while (j.ok() && log.older(cursor, r)) {
    if (++scanned % kAliveEvery == 0) alive();
    if (q.hasSince && !seqAfter(r.seq, q.since)) break;
    if (!matches(q, r)) continue;
    if (written == q.limit) {
      more = true;
      break;
    }
    char client[16];
    formatClient(r.client, client);
    j << (written++ ? ",{\"seq\":" : "{\"seq\":") << r.seq
      << ",\"ageMs\":" << (nowMs > r.atMs ? nowMs - r.atMs : uint64_t{0}) << ",\"client\":\"" << client
      << "\",\"name\":" << (r.nameLen ? util::JsonQuoted{r.name, r.nameLen} : util::JsonQuoted{".", 1})
      << ",\"qtype\":" << r.qtype << ",\"outcome\":\"" << outcomeName(r.outcome) << "\",\"rcode\":" << r.rcode
      << ",\"ms\":" << r.durationMs;
    if (r.reason != QueryReason::kNone) j << ",\"by\":\"" << reasonName(r.reason) << "\"";
    if (r.targetLen) j << ",\"leadsTo\":" << util::JsonQuoted{r.target, r.targetLen};
    j << "}";
  }
  j << "],\"more\":" << (more ? "true" : "false") << "}";
  return j.ok();
}

}  // namespace diag
