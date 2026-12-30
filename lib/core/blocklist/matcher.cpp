#include "blocklist/matcher.h"

#include <algorithm>
#include <utility>

#include "dns/name.h"

namespace blocklist {

void DomainSet::add(const char* name, size_t len) {
  hashes_.push(hashDomain(name, len));
}

void DomainSet::finalize() {
  uint64_t* first = hashes_.data();
  std::sort(first, first + hashes_.size());
  hashes_.truncate(static_cast<size_t>(std::unique(first, first + hashes_.size()) - first));
}

bool DomainSet::contains(uint64_t hash48) const {
  return std::binary_search(hashes_.data(), hashes_.data() + hashes_.size(), hash48);
}

void Matcher::setCustom(DomainSet block, DomainSet allow) {
  std::lock_guard<std::mutex> lock(customMutex_);
  // Swapped: the old sets are freed after the lock, which DNS lookups wait for.
  std::swap(customBlock_, block);
  std::swap(customAllow_, allow);
}

MatchResult Matcher::match(const char* name, size_t len) const {
  if (len == 0) return MatchResult::kNone;
  // At most 127 labels fit in a valid DNS name (one character and a dot
  // per label). Save hashes only when custom rules need them; the main list
  // can then reuse them without holding the custom-rules mutex during file I/O.
  constexpr size_t kMaxCandidates = (dns::kMaxNameText + 1) / 2;
  uint64_t hashes[kMaxCandidates];
  size_t count = 0;
  bool overflow = false;
  {
    std::lock_guard<std::mutex> lock(customMutex_);
    const bool hasAllow = customAllow_.size() != 0;
    const bool hasBlock = customBlock_.size() != 0;
    if (hasAllow || hasBlock) {
      bool blocked = false;
      bool allowed = false;
      forEachCandidate(name, len, [&](uint64_t h) {
        if (count < kMaxCandidates)
          hashes[count++] = h;
        else
          overflow = true;  // defensive fallback for non-DNS callers
        if (hasAllow && customAllow_.contains(h)) {
          allowed = true;
          return true;
        }
        if (hasBlock && !blocked && customBlock_.contains(h)) blocked = true;
        return blocked && !hasAllow;
      });
      if (allowed) return MatchResult::kAllowed;
      if (blocked) return MatchResult::kBlocked;
    }
  }
  IndexHolder::ReadGuard g = index_.acquire();
  const IIndex* idx = g.get();
  if (idx) {
    if (!count || overflow) {
      // No custom rules, or an overlong/non-DNS name: keep the original lazy walk.
      if (forEachCandidate(name, len, [idx](uint64_t h) { return idx->contains(h); }))
        return MatchResult::kBlocked;
    } else {
      for (size_t i = 0; i < count; i++)
        if (idx->contains(hashes[i])) return MatchResult::kBlocked;
    }
  }
  return MatchResult::kNone;
}

}  // namespace blocklist
