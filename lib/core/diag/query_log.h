#pragma once
// The query log: what each client asked and how it was answered, newest records only,
// in RAM only (ARCHITECTURE.md §4.4). A byte ring over one caller-provided buffer with
// variable-length records, so short names cost little; the oldest are dropped whole.
//
// Written from the DNS tasks: record() never allocates, logs or blocks beyond a short
// lock around one bounded copy. The lock is a leaf: nothing else is locked inside it.
// Readers copy one record per lock, so a scan never holds up a query, and tolerate
// records being dropped meanwhile.
//
// Privacy: the level is applied when writing, under the same lock as the erase that a
// stricter level brings. So once setLevel() returns, nothing recorded under the old
// level is left, and a query that was in flight is recorded under the new one.

#include <cstddef>
#include <cstdint>

#include "dns/name.h"
#include "hal/clock.h"
#include "hal/lock.h"

namespace diag {

enum class QueryOutcome : uint8_t {
  kBlocked,    // sinkholed by a rule or the list
  kBanned,     // the client is banned
  kRewritten,  // a DNS rewrite, also when an upstream answered for its target
  kLocal,      // a name the device answers itself
  kCached,
  kForwarded,  // answered by an upstream, whatever its rcode
  kFailed,     // nobody answered (timeout) or the device itself refused or gave up
};
constexpr uint8_t kQueryOutcomes = 7;

// What the profile of the device had to do with it (lib/core/family).
enum class QueryReason : uint8_t {
  kNone,
  kProfile,  // a rule, a blocked service or safe search of the profile
  kClosed,   // no internet for the profile then: a bedtime or a pause
  // The answer decided (dns/answer_check.h). kProfile with a target: a limit of the profile did.
  kCname,      // the name leads to a blocked one
  kRebind,     // a public name with an address of the home
  kNoAddress,  // 0.0.0.0 or ::, mostly since the upstream blocks it
  kStale,      // an old answer, as no upstream answered (ARCHITECTURE.md §7.4)
};

const char* outcomeName(QueryOutcome o);
const char* reasonName(QueryReason r);  // "", "profile", "closed", "cname", "rebind", "no_address", "stale"
bool parseOutcome(const char* s, size_t len, QueryOutcome& out);

// Setting "qlog", from least to most private.
enum class QueryLogLevel : uint8_t {
  kFull,
  kAnon,  // without the client's address
  kOff,
};

const char* queryLogLevelName(QueryLogLevel l);
bool parseQueryLogLevel(const char* s, QueryLogLevel& out);

// What to record for a reply: `planned`, or kFailed when no reply could be built at all.
// `rcode` gets the code in the reply's header, whoever it came from.
QueryOutcome finalOutcome(QueryOutcome planned, const uint8_t* reply, size_t len, uint8_t& rcode);

struct QueryRecord {
  uint32_t seq = 0;     // counts every record since boot; wraps
  uint64_t atMs = 0;    // IClock::monotonicMs()
  uint32_t client = 0;  // network byte order; 0 = not recorded (kAnon)
  uint16_t qtype = 0;
  uint16_t durationMs = 0;  // 65535 = that or longer
  QueryOutcome outcome = QueryOutcome::kLocal;
  QueryReason reason = QueryReason::kNone;
  uint8_t rcode = 0;
  uint8_t nameLen = 0;
  char name[dns::kMaxNameText + 1] = {0};  // lowercase, no trailing dot; "" = the root
  // Where the answer leads, if that is why it was refused: a name or an address. "" = nothing.
  uint8_t targetLen = 0;
  char target[dns::kMaxNameText + 1] = {0};
};

struct QueryLogInfo {
  bool available = false;
  QueryLogLevel level = QueryLogLevel::kOff;
  uint32_t newest = 0;  // sequence number of the last record, kept when the log is cleared
  uint32_t reset = 0;   // changes when the log is erased or the device restarts
};

class QueryLog {
 public:
  static constexpr size_t kDefaultBytes = 256 * 1024;  // ~4,800 records of typical names

  // `mem` must outlive the log; the largest power of two that fits in it is used. If it
  // is null the log is unavailable: every call is a no-op and `lock` is never touched.
  // `reset` should differ from boot to boot.
  QueryLog(uint8_t* mem, size_t bytes, hal::ILock& lock, const hal::IClock& clock, QueryLogLevel level,
           uint32_t reset, uint32_t firstSeq = 1);
  QueryLog(const QueryLog&) = delete;
  QueryLog& operator=(const QueryLog&) = delete;

  bool available() const { return cap_ != 0; }

  // Any task, one call per finished query. `name` is lowercase already (dns::Query).
  // `target`: QueryRecord::target. The device's own lookups (127.0.0.0/8) are skipped.
  void record(uint32_t clientIpv4, const char* name, size_t nameLen, uint16_t qtype, QueryOutcome outcome,
              uint8_t rcode, uint32_t durationMs, QueryReason reason = QueryReason::kNone,
              const char* target = nullptr, size_t targetLen = 0);

  // Applies at once; a stricter level also erases the log. Not from the DNS tasks: the
  // erase overwrites the whole buffer, in short pieces.
  void setLevel(QueryLogLevel level);
  void clear();

  // Reading, newest to oldest. open() starts at the newest record; info and cursor are
  // taken together, so no record is newer than info.newest but missing from the scan.
  struct Cursor {
    uint64_t pos = 0;
  };
  QueryLogInfo open(Cursor& c);
  // The next older record; false at the end, or once writers have dropped the rest.
  bool older(Cursor& c, QueryRecord& out);

  static constexpr size_t recordBytes(size_t nameLen, size_t targetLen = 0) {
    return kHeader + nameLen + 1 + (targetLen ? targetLen + 3 : 0);
  }
  static constexpr size_t kMaxRecord = 21 + 2 * dns::kMaxNameText + 4;

 private:
  // Record: header, name, then the name length again so a reader can step backwards. The few with a
  // target have, after the name: target length, target, target length, name length, kHasTarget.
  static constexpr uint8_t kHasTarget = 0xFF;  // no name is that long
  static constexpr size_t kHeader = 21;
  static constexpr size_t kWipePiece = 1024;

  uint8_t at(uint64_t pos) const { return mem_[static_cast<size_t>(pos) & (cap_ - 1)]; }
  void put(uint64_t pos, const uint8_t* src, size_t n);
  void get(uint64_t pos, uint8_t* dst, size_t n) const;
  size_t sizeFrom(uint64_t begin) const;  // of the record that begins there ...
  size_t sizeTo(uint64_t end) const;      // ... or ends there
  void eraseLocked();
  void wipeFree();

  uint8_t* mem_;
  size_t cap_ = 0;  // a power of two, 0 = unavailable
  hal::ILock& lock_;
  const hal::IClock& clock_;
  QueryLogLevel level_;
  uint32_t reset_;
  uint32_t nextSeq_;
  // Byte positions since boot (offset = position mod cap_). Live records: [begin_, end_).
  uint64_t begin_ = 0;
  uint64_t end_ = 0;
};

}  // namespace diag
