#pragma once
// Decides whether a name is blocked: custom allowlist first, then custom blocklist,
// then the main list. A rule for a domain also covers its subdomains, so for
// "a.b.example.com" we check the name and each parent down to two labels.

#include <cstddef>
#include <cstdint>
#include <mutex>

#include "blocklist/index.h"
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
  size_t size() const { return hashes_.size(); }

 private:
  util::Block<uint64_t> hashes_;
};

enum class MatchResult { kNone, kBlocked, kAllowed };

class Matcher {
 public:
  explicit Matcher(const IndexHolder& index) : index_(index) {}

  // Replaces both custom sets at once (web task). Lookups never see a half-update.
  void setCustom(DomainSet block, DomainSet allow);

  // `name`: lowercase, no trailing dot. Allocation-free.
  MatchResult match(const char* name, size_t len) const;

 private:
  const IndexHolder& index_;
  mutable std::mutex customMutex_;
  DomainSet customBlock_;
  DomainSet customAllow_;
};

// Calls fn(hash) for the name and each parent with at least two labels; stops early
// when fn returns true. Returns whether any call returned true.
template <typename Fn>
bool forEachCandidate(const char* name, size_t len, Fn fn) {
  size_t lastDot = len;
  while (lastDot > 0 && name[lastDot - 1] != '.') lastDot--;
  size_t start = 0;
  while (start < len) {
    if (fn(hashDomain(name + start, len - start))) return true;
    // Advance to the next label; stop before the last label.
    size_t dot = start;
    while (dot < len && name[dot] != '.') dot++;
    if (dot >= len || dot + 1 >= lastDot) break;
    start = dot + 1;
  }
  return false;
}

}  // namespace blocklist
