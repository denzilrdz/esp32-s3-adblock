#include "diag/query_log.h"

#include <cstring>
#include <initializer_list>

namespace diag {

namespace {

const char* const kOutcomeNames[kQueryOutcomes] = {"blocked", "banned",    "rewritten", "local",
                                                   "cached",  "forwarded", "failed"};
const char* const kLevelNames[] = {"full", "anon", "off"};

constexpr uint8_t kServFail = 2;
constexpr size_t kDnsHeader = 12;

class Guard {
 public:
  explicit Guard(hal::ILock& l) : l_(l) { l_.lock(); }
  ~Guard() { l_.unlock(); }
  Guard(const Guard&) = delete;
  Guard& operator=(const Guard&) = delete;

 private:
  hal::ILock& l_;
};

// Little-endian fields at fixed offsets of the record header.
constexpr size_t kAtNameLen = 0, kAtOutcome = 1, kAtSeq = 2, kAtTime = 6, kAtClient = 12, kAtQtype = 16,
                 kAtDuration = 18, kAtRcode = 20;
constexpr uint8_t kTargetBit = 0x08;  // in the byte of outcome (0-2) and reason (4-7)
static_assert(kQueryOutcomes <= 8, "three bits");

void store(uint8_t* p, uint64_t v, size_t bytes) {
  for (size_t i = 0; i < bytes; i++) p[i] = static_cast<uint8_t>(v >> (8 * i));
}
uint64_t fetch(const uint8_t* p, size_t bytes) {
  uint64_t v = 0;
  for (size_t i = 0; i < bytes; i++) v |= static_cast<uint64_t>(p[i]) << (8 * i);
  return v;
}

}  // namespace

const char* outcomeName(QueryOutcome o) {
  const auto i = static_cast<uint8_t>(o);
  return i < kQueryOutcomes ? kOutcomeNames[i] : "failed";
}

const char* reasonName(QueryReason r) {
  switch (r) {
    case QueryReason::kNone: break;
    case QueryReason::kProfile: return "profile";
    case QueryReason::kClosed: return "closed";
    case QueryReason::kCname: return "cname";
    case QueryReason::kRebind: return "rebind";
    case QueryReason::kNoAddress: return "no_address";
    case QueryReason::kStale: return "stale";
  }
  return "";
}

bool parseOutcome(const char* s, size_t len, QueryOutcome& out) {
  for (uint8_t i = 0; i < kQueryOutcomes; i++)
    if (strlen(kOutcomeNames[i]) == len && memcmp(kOutcomeNames[i], s, len) == 0) {
      out = static_cast<QueryOutcome>(i);
      return true;
    }
  return false;
}

const char* queryLogLevelName(QueryLogLevel l) {
  return kLevelNames[static_cast<uint8_t>(l)];
}

bool parseQueryLogLevel(const char* s, QueryLogLevel& out) {
  for (const QueryLogLevel l : {QueryLogLevel::kFull, QueryLogLevel::kAnon, QueryLogLevel::kOff})
    if (strcmp(s, queryLogLevelName(l)) == 0) {
      out = l;
      return true;
    }
  return false;
}

QueryOutcome finalOutcome(QueryOutcome planned, const uint8_t* reply, size_t len, uint8_t& rcode) {
  if (len < kDnsHeader) {
    rcode = kServFail;
    return QueryOutcome::kFailed;
  }
  rcode = reply[3] & 0x0F;
  return planned;
}

QueryLog::QueryLog(uint8_t* mem, size_t bytes, hal::ILock& lock, const hal::IClock& clock,
                   QueryLogLevel level, uint32_t reset, uint32_t firstSeq)
    : mem_(mem), lock_(lock), clock_(clock), level_(level), reset_(reset), nextSeq_(firstSeq) {
  static_assert(kMaxRecord == recordBytes(dns::kMaxNameText, dns::kMaxNameText), "room for any record");
  if (!mem || bytes < kMaxRecord) return;
  cap_ = 1;
  while (cap_ <= bytes / 2) cap_ *= 2;
  memset(mem_, 0, cap_);  // PSRAM keeps an earlier boot's log over a software restart
}

void QueryLog::put(uint64_t pos, const uint8_t* src, size_t n) {
  const size_t off = static_cast<size_t>(pos) & (cap_ - 1);
  const size_t first = n < cap_ - off ? n : cap_ - off;
  memcpy(mem_ + off, src, first);
  if (n > first) memcpy(mem_, src + first, n - first);
}

void QueryLog::get(uint64_t pos, uint8_t* dst, size_t n) const {
  const size_t off = static_cast<size_t>(pos) & (cap_ - 1);
  const size_t first = n < cap_ - off ? n : cap_ - off;
  memcpy(dst, mem_ + off, first);
  if (n > first) memcpy(dst + first, mem_, n - first);
}

void QueryLog::record(uint32_t clientIpv4, const char* name, size_t nameLen, uint16_t qtype,
                      QueryOutcome outcome, uint8_t rcode, uint32_t durationMs, QueryReason reason,
                      const char* target, size_t targetLen) {
  if (!cap_ || *reinterpret_cast<const uint8_t*>(&clientIpv4) == 127) return;
  if (nameLen > dns::kMaxNameText) nameLen = dns::kMaxNameText;
  uint8_t head[kHeader];
  if (!target) targetLen = 0;
  if (targetLen > dns::kMaxNameText) targetLen = dns::kMaxNameText;
  const uint8_t n = static_cast<uint8_t>(nameLen), t = static_cast<uint8_t>(targetLen);
  const uint8_t tail[] = {t, n, kHasTarget};
  const size_t size = recordBytes(nameLen, targetLen);
  head[kAtNameLen] = static_cast<uint8_t>(nameLen);
  head[kAtOutcome] = static_cast<uint8_t>(static_cast<uint8_t>(outcome) | (t ? kTargetBit : 0) |
                                          static_cast<uint8_t>(reason) << 4);
  store(head + kAtTime, clock_.monotonicMs(), 6);
  store(head + kAtQtype, qtype, 2);
  store(head + kAtDuration, durationMs < 0xFFFF ? durationMs : 0xFFFF, 2);
  head[kAtRcode] = rcode;

  Guard g(lock_);
  if (level_ == QueryLogLevel::kOff) return;
  const uint32_t client = level_ == QueryLogLevel::kFull ? clientIpv4 : 0;
  memcpy(head + kAtClient, &client, 4);
  store(head + kAtSeq, nextSeq_++, 4);
  // At most 25 turns: the smallest records in the space of the largest.
  while (end_ + size - begin_ > cap_) begin_ += sizeFrom(begin_);
  put(end_, head, kHeader);
  put(end_ + kHeader, reinterpret_cast<const uint8_t*>(name), nameLen);
  if (t) {
    put(end_ + kHeader + nameLen, &t, 1);
    put(end_ + kHeader + nameLen + 1, reinterpret_cast<const uint8_t*>(target), targetLen);
    put(end_ + size - 3, tail, 3);
  } else {
    put(end_ + size - 1, &n, 1);
  }
  end_ += size;
}

size_t QueryLog::sizeFrom(uint64_t begin) const {
  const size_t name = at(begin);
  return recordBytes(name, at(begin + kAtOutcome) & kTargetBit ? at(begin + kHeader + name) : 0);
}

size_t QueryLog::sizeTo(uint64_t end) const {
  const uint8_t last = at(end - 1);
  return last == kHasTarget ? recordBytes(at(end - 2), at(end - 3)) : recordBytes(last);
}

void QueryLog::eraseLocked() {
  begin_ = end_;
  reset_++;
}

// Overwrites the space no record uses, so that erased names are gone from memory. In
// pieces: the DNS tasks wait for the lock. Records written meanwhile move end_ forward
// and are skipped.
void QueryLog::wipeFree() {
  uint64_t pos = 0, stop = 0;
  bool started = false;
  while (true) {
    Guard g(lock_);
    if (!started) stop = begin_ + cap_;
    started = true;
    if (pos < end_) pos = end_;
    if (pos >= stop) return;
    const size_t off = static_cast<size_t>(pos) & (cap_ - 1);
    size_t n = cap_ - off < kWipePiece ? cap_ - off : kWipePiece;
    if (n > stop - pos) n = static_cast<size_t>(stop - pos);
    memset(mem_ + off, 0, n);
    pos += n;
  }
}

void QueryLog::setLevel(QueryLogLevel level) {
  if (!cap_) {
    level_ = level;
    return;
  }
  bool stricter;
  {
    Guard g(lock_);
    stricter = level > level_;
    level_ = level;
    if (stricter) eraseLocked();
  }
  if (stricter) wipeFree();
}

void QueryLog::clear() {
  if (!cap_) return;
  {
    Guard g(lock_);
    eraseLocked();
  }
  wipeFree();
}

QueryLogInfo QueryLog::open(Cursor& c) {
  QueryLogInfo i;
  if (!cap_) {
    i.level = level_;
    i.reset = reset_;
    return i;
  }
  Guard g(lock_);
  c.pos = end_;
  i.available = true;
  i.level = level_;
  i.newest = nextSeq_ - 1;
  i.reset = reset_;
  return i;
}

bool QueryLog::older(Cursor& c, QueryRecord& out) {
  if (!cap_) return false;
  uint8_t rec[kMaxRecord];
  {
    Guard g(lock_);
    // Positions only grow and begin_ is always a record boundary, so a cursor above it
    // still ends a whole record. At or below it, the rest has been dropped.
    if (c.pos <= begin_) return false;
    const size_t size = sizeTo(c.pos);
    c.pos -= size;
    get(c.pos, rec, size);
  }
  out.nameLen = rec[kAtNameLen];
  out.outcome = static_cast<QueryOutcome>(rec[kAtOutcome] & 0x07);
  out.reason = static_cast<QueryReason>(rec[kAtOutcome] >> 4);
  out.seq = static_cast<uint32_t>(fetch(rec + kAtSeq, 4));
  out.atMs = fetch(rec + kAtTime, 6);
  memcpy(&out.client, rec + kAtClient, 4);
  out.qtype = static_cast<uint16_t>(fetch(rec + kAtQtype, 2));
  out.durationMs = static_cast<uint16_t>(fetch(rec + kAtDuration, 2));
  out.rcode = rec[kAtRcode];
  memcpy(out.name, rec + kHeader, out.nameLen);
  out.name[out.nameLen] = 0;
  const uint8_t* const after = rec + kHeader + out.nameLen;
  out.targetLen = rec[kAtOutcome] & kTargetBit ? *after : 0;
  memcpy(out.target, after + 1, out.targetLen);
  out.target[out.targetLen] = 0;
  return true;
}

}  // namespace diag
