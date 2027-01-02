#pragma once
// Decides whether a name is blocked: custom allowlist first, then custom blocklist,
// then the main list. A rule for a domain also covers its subdomains, so for
// "a.b.example.com" we check the name and each parent down to two labels. Custom rules can
// also be patterns (pattern_set.h), which are asked after the domains of their list.

#include <cstddef>
#include <cstdint>
#include <mutex>

#include "blocklist/index.h"
#include "blocklist/pattern_set.h"
#include "dns/answer_check.h"
#include "util/block.h"

namespace blocklist {

// Small sorted set of 48-bit domain hashes (custom rules, at most a few thousand).
class DomainSet {
 public:
  DomainSet() = default;  // stays empty
  explicit DomainSet(util::Memory memory) : hashes_(memory) {}
  bool reserve(size_t names) { return hashes_.reserve(names); }
  void add(const char* name, size_t len);
  bool ok() const { return hashes_.ok(); }  // false: out of memory, names are missing
  void finalize();                          // sort + dedupe; call after adding
  bool contains(uint64_t hash48) const;
  void remove(uint64_t hash48);  // after finalize(); moves at most the whole set, no allocation
  size_t size() const { return hashes_.size(); }

 private:
  util::Block<uint64_t> hashes_;
};

enum class MatchResult { kNone, kBlocked, kAllowed };

// For GET /api/why (diag/why.h): which rule decided. Real queries pass none.
enum class MatchSource { kNone, kCustomAllow, kCustomBlock, kMainList };
struct MatchTrace {
  static constexpr size_t kNoRule = static_cast<size_t>(-1);
  // In: the custom rule for the parent at this offset in the name doesn't count.
  size_t skipAllow = kNoRule;
  size_t skipBlock = kNoRule;
  // In: the same for a custom rule that is a pattern, by its text.
  const char* skipAllowPattern = nullptr;
  const char* skipBlockPattern = nullptr;
  // In: where to write the pattern that matched, kMaxPatternText + 1 bytes, or null.
  char* pattern = nullptr;
  // Out: the rule is for the parent at `offset` (0 = the name itself). kNoRule: it is `pattern`.
  MatchSource source = MatchSource::kNone;
  size_t offset = 0;
};

class Matcher {
 public:
  explicit Matcher(const IndexHolder& index) : index_(index) {}

  // Replaces all custom sets at once. Lookups never see a half-update.
  void setCustom(DomainSet block, DomainSet allow, PatternSet blockPatterns = {},
                 PatternSet allowPatterns = {});
  // Takes one custom allow rule away, in place: works without memory. Lookups wait while up
  // to 8 KB are moved.
  void dropAllow(uint64_t hash48);

  // `name`: lowercase, no trailing dot. Allocation-free.
  MatchResult match(const char* name, size_t len, MatchTrace* trace = nullptr) const;
  // `rulesOnly`: what the main list blocks doesn't count.
  bool blocks(const char* name, size_t len, bool rulesOnly) const {
    MatchTrace t;
    return match(name, len, rulesOnly ? &t : nullptr) == MatchResult::kBlocked &&
           !(rulesOnly && t.source == MatchSource::kMainList);
  }

  dns::ListStep step(const char* name, size_t len) const {
    MatchTrace t;
    switch (match(name, len, &t)) {
      case MatchResult::kNone: break;
      case MatchResult::kAllowed: return dns::ListStep::kAllowed;
      case MatchResult::kBlocked:
        return t.source == MatchSource::kMainList ? dns::ListStep::kMainList : dns::ListStep::kOwnBlock;
    }
    return dns::ListStep::kNone;
  }

 private:
  const IndexHolder& index_;
  mutable std::mutex customMutex_;
  DomainSet customBlock_;
  DomainSet customAllow_;
  PatternSet blockPatterns_;
  PatternSet allowPatterns_;
};

// Calls fn(hash, offset) for the name and each parent with at least two labels; stops early
// when fn returns true. Returns whether any call returned true.
template <typename Fn>
bool forEachCandidate(const char* name, size_t len, Fn fn) {
  size_t lastDot = len;
  while (lastDot > 0 && name[lastDot - 1] != '.') lastDot--;
  size_t start = 0;
  while (start < len) {
    if (fn(hashDomain(name + start, len - start), start)) return true;
    // Advance to the next label; stop before the last label.
    size_t dot = start;
    while (dot < len && name[dot] != '.') dot++;
    if (dot >= len || dot + 1 >= lastDot) break;
    start = dot + 1;
  }
  return false;
}

}  // namespace blocklist
