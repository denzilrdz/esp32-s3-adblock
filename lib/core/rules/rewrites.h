#pragma once
// DNS rewrites (dashboard "Rewrites", ARCHITECTURE.md §5.7): answer a name with a fixed
// IPv4/IPv6 address or alias it to another name, for 1 minute to 24 hours or for good.
//
//  - Domain: an exact name ("nas", "app.example.com") or a wildcard "*.example.com"
//    that covers every subdomain but not example.com itself. An exact entry wins over
//    any wildcard; among wildcards the longest (most specific) wins.
//  - Per name: one IPv4 and/or one IPv6, or one alias (CNAME), never both (RFC 1034
//    §3.6.2). Adding the same name and kind again replaces its answer and time.
//  - Names answered locally anyway (localhost, private reverse zones, .local,
//    resolver.arpa, the Firefox/iCloud canaries) can't be rewritten or be alias targets.
//    Private-use names (.lan, .internal, home.arpa) can: a rewrite wins over their
//    local NXDOMAIN.
//  - Times are monotonic milliseconds, so a wall-clock jump never ends a rewrite early.
//    The file stores absolute Unix expiry times; entries loaded from it wait ("pending")
//    until the clock is synced, then get their remaining time back or are dropped.
//  - A permanent rewrite has no end time, so it never waits for the clock. Its expiry in
//    the file is 0: firmware up to v0.10.0 skips such a line.
//
// Not thread-safe: the owner (rules/rewrite_store.h) locks around every call. resolve() is
// allocation-free (DNS hot path).

#include <cstddef>
#include <cstdint>
#include <memory>

#include "dns/rewrite_reply.h"
#include "util/block.h"

namespace rules {

enum class TargetKind : uint8_t { kIpv4, kIpv6, kName };

enum class RewriteStatus {
  kAdded,
  kUpdated,            // same name and kind: answer/time replaced
  kReplacedPermanent,  // the same, by one with an end: the name has none after it
  kRemoved,
  kBadDomain,
  kLocalName,  // answered locally (localhost, .local, private reverse, resolver.arpa, canaries)
  kBadTarget,
  kSelfTarget,
  kLoop,  // the alias would loop or make a chain longer than dns::kMaxRewriteHops
  kBadDuration,
  kConflict,  // address and alias for the same name
  kFull,
  kNotFound,
  kNotLoaded,  // the saved rewrites can't be read: an edit would lose them (rewrite_store.h)
};

const char* rewriteStatusMessage(RewriteStatus s);
inline bool rewriteOk(RewriteStatus s) {
  return s == RewriteStatus::kAdded || s == RewriteStatus::kUpdated ||
         s == RewriteStatus::kReplacedPermanent || s == RewriteStatus::kRemoved;
}

constexpr size_t kRewriteTextMax = 253;  // dotted name without trailing dot

// One row for the dashboard.
struct RewriteView {
  char domain[kRewriteTextMax + 3] = {0};  // with "*." for a wildcard
  char target[kRewriteTextMax + 1] = {0};  // canonical IP text or name
  TargetKind kind = TargetKind::kIpv4;
  bool pending = false;      // loaded from flash, waiting for the clock
  uint32_t secondsLeft = 0;  // rounded up; 0 while pending, and for a permanent one
  bool permanent() const { return !pending && secondsLeft == 0; }
};

class RewriteTable {
 public:
  static constexpr size_t kMax = 64;
  static constexpr uint32_t kMaxMinutes = 24 * 60;
  static constexpr uint32_t kForGood = 0;  // `minutes` of a permanent rewrite
  // One line per entry: "<domain> <target> <unix expiry>\n".
  static constexpr size_t kMaxTextBytes = kMax * (kRewriteTextMax + 2 + 1 + kRewriteTextMax + 1 + 20 + 1);
  // A loaded entry with more time left than this has a bad clock behind it: dropped.
  static constexpr int64_t kMaxLoadSeconds = static_cast<int64_t>(kMaxMinutes) * 60 + 60;

  RewriteTable() = default;
  RewriteTable(const RewriteTable&) = delete;
  RewriteTable& operator=(const RewriteTable& other);  // copies the entries in use only

  // Replaces an entry with the same name and kind, a permanent one too. The minutes are
  // 1..kMaxMinutes or kForGood.
  RewriteStatus add(const char* domain, const char* target, uint32_t minutes, uint64_t nowMs);
  // One permanent rewrite of a settings file: the checks of add(), except for loops. Their
  // result depends on the order in the file, so the caller checks once at the end
  // (loopingAlias()).
  RewriteStatus addFromFile(const char* domain, const char* target);
  RewriteStatus remove(const char* domain, const char* target);
  // Whether add() or remove() with these two would replace or remove a permanent one.
  bool permanentAt(const char* domain, const char* target) const;
  void clear() { count_ = 0; }

  // `qname`: lowercase, no trailing dot (dns::Query::qname). Follows aliases through
  // the table (up to dns::kMaxRewriteHops). False if no active rewrite matches: `out` is
  // then as it was.
  bool resolve(const char* qname, size_t len, uint64_t nowMs, dns::RewriteAnswer& out) const;

  // The entry that resolve() starts from, as the user typed it ("*.example.com"), for
  // GET /api/why. False if none applies.
  bool matchedBy(const char* qname, size_t len, uint64_t nowMs, char* out, size_t cap) const;

  // The first alias whose chain loops or is too long, as the user typed it: now, or once the
  // entries that wait for the clock are active. add() refuses to make one, but it can appear
  // when the entry that ended the chain is removed or expires.
  bool loopingAlias(uint64_t nowMs, char* out, size_t cap) const;

  // For a settings file: drops the timed entries.
  void keepPermanent();
  // Settings import: becomes `next` (permanent entries without a loop) plus the timed entries
  // of `current`, except those that `next` replaces (same name and kind, or an address against
  // an alias), that find no room, or whose alias would loop. Returns how many were left out.
  size_t merge(const RewriteTable& current, const RewriteTable& next, uint64_t nowMs);

  // Maintenance. Drops expired entries; returns how many.
  size_t purgeExpired(uint64_t nowMs);
  // Gives pending entries their remaining time once the clock is synced; drops those
  // already expired or impossibly far away. Returns how many were dropped.
  size_t activate(uint64_t nowMs, int64_t unixNow);
  bool hasPending() const;

  // Whole lines only. False if active timed entries were left out because the clock is not
  // synced: their absolute expiry is unknown. The rest is written. Expired entries are left out.
  bool serialize(char* out, size_t cap, size_t& written, uint64_t nowMs, bool synced, int64_t unixNow) const;
  // Replaces the table with the file's valid lines; the timed ones are pending. Malformed,
  // duplicate, conflicting and excess lines are skipped. Returns the number loaded. `all` = false: a
  // line other than a duplicate or one for a local name was skipped, so a rewrite may be missing.
  size_t parse(const char* text, size_t len, bool* all = nullptr);

  size_t list(RewriteView* out, size_t max, uint64_t nowMs) const;
  // Entry `i` < size(). False if it has expired.
  bool view(size_t i, uint64_t nowMs, RewriteView& out) const;
  size_t size() const { return count_; }

 private:
  static constexpr uint64_t kNever = UINT64_MAX;  // expiresMs of a permanent entry

  struct Entry {
    char domain[kRewriteTextMax + 1];  // without "*."
    uint8_t domainLen;
    bool wildcard;
    TargetKind kind;
    char target[kRewriteTextMax + 1];  // canonical text
    uint8_t targetLen;
    uint8_t addr[16];
    bool pending;
    uint64_t expiresMs;   // active entries
    int64_t expiresUnix;  // pending entries
    bool permanent() const { return !pending && expiresMs == kNever; }
  };

  // `waiting`: entries that wait for the clock count as active.
  static bool active(const Entry& e, uint64_t nowMs, bool waiting) {
    return e.pending ? waiting : nowMs < e.expiresMs;
  }
  // Like the resolve() of a name that alias `i` answers, counting the hops only.
  bool chainEnds(size_t i, uint64_t nowMs, bool waiting) const;
  // Finds the rewrite group for `name` (exact first, then the longest wildcard).
  // Fills the indices of its IPv4/IPv6/alias entries (-1 = none); false if none.
  bool findGroup(const char* name, size_t len, uint64_t nowMs, bool waiting, int& v4, int& v6,
                 int& alias) const;
  int find(const char* domain, size_t len, bool wildcard, TargetKind kind) const;  // any state
  // Reads and checks everything but the duration.
  static RewriteStatus parseEntry(const char* domain, const char* target, Entry& e);
  bool conflicts(const Entry& e) const;  // an address and an alias for the same name
  RewriteStatus insert(const Entry& e);  // after validation: duplicate/conflict/full checks
  void erase(size_t i);

  Entry entries_[kMax + 1];  // the one after the last is where a new entry is made (saves stack)
  size_t count_ = 0;
};

// A table in `memory` (~35 KB); null if there is no room.
using RewriteTablePtr = std::shared_ptr<RewriteTable>;
RewriteTablePtr makeRewriteTable(util::Memory memory);

// Input parsing (exposed for tests and the dashboard).
// Lowercases and trims; strips one trailing dot; "*." prefix -> wildcard (if allowed).
RewriteStatus parseRewriteDomain(const char* in, char* out, uint8_t& outLen, bool& wildcard);
// IP (dotted IPv4 without leading zeros, or IPv6 incl. "::" and an embedded IPv4) or a
// name. `text` gets the canonical form (RFC 5952 for IPv6).
RewriteStatus parseRewriteTarget(const char* in, TargetKind& kind, uint8_t addr[16], char* text,
                                 uint8_t& textLen);
bool parseIpv4Strict(const char* s, size_t len, uint8_t out[4]);
bool parseIpv6(const char* s, size_t len, uint8_t out[16]);
size_t formatIpv6(const uint8_t a[16], char* out, size_t cap);  // RFC 5952

}  // namespace rules
