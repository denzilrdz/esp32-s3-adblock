#include "blocklist/matcher.h"

#include <algorithm>
#include <cstring>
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

void DomainSet::remove(uint64_t hash48) {
  uint64_t* const end = hashes_.data() + hashes_.size();
  uint64_t* const at = std::lower_bound(hashes_.data(), end, hash48);
  if (at == end || *at != hash48) return;
  std::copy(at + 1, end, at);
  hashes_.truncate(hashes_.size() - 1);
}

void Matcher::dropAllow(uint64_t hash48) {
  std::lock_guard<std::mutex> lock(customMutex_);
  customAllow_.remove(hash48);
}

void Matcher::setCustom(DomainSet block, DomainSet allow, PatternSet blockPatterns,
                        PatternSet allowPatterns) {
  // The old sets are freed after the lock: every lookup takes it.
  std::lock_guard<std::mutex> lock(customMutex_);
  std::swap(customBlock_, block);
  std::swap(customAllow_, allow);
  std::swap(blockPatterns_, blockPatterns);
  std::swap(allowPatterns_, allowPatterns);
}

MatchResult Matcher::match(const char* name, size_t len, MatchTrace* trace) const {
  const auto decided = [trace](MatchSource source, size_t offset) {
    if (trace) {
      trace->source = source;
      trace->offset = offset;
    }
    return source == MatchSource::kCustomAllow ? MatchResult::kAllowed : MatchResult::kBlocked;
  };
  const auto byPattern = [&](MatchSource source, const Pattern& p) {
    if (trace && trace->pattern) {
      memcpy(trace->pattern, p.text(), p.size());
      trace->pattern[p.size()] = 0;
    }
    return decided(source, MatchTrace::kNoRule);
  };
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
    bool blocked = false;
    bool allowed = false;
    size_t at = 0;  // the rule's offset in the name
    if (hasAllow || hasBlock) {
      forEachCandidate(name, len, [&](uint64_t h, size_t offset) {
        if (count < kMaxCandidates)
          hashes[count++] = h;
        else
          overflow = true;  // defensive fallback for non-DNS callers
        if (hasAllow && customAllow_.contains(h) && !(trace && trace->skipAllow == offset)) {
          allowed = true;
          at = offset;
          return true;
        }
        if (hasBlock && !blocked && customBlock_.contains(h) && !(trace && trace->skipBlock == offset)) {
          blocked = true;
          at = offset;
        }
        return blocked && !hasAllow;
      });
    }
    if (allowed) return decided(MatchSource::kCustomAllow, at);
    if (const Pattern* p = allowPatterns_.match(name, len, trace ? trace->skipAllowPattern : nullptr))
      return byPattern(MatchSource::kCustomAllow, *p);
    if (blocked) return decided(MatchSource::kCustomBlock, at);
    if (const Pattern* p = blockPatterns_.match(name, len, trace ? trace->skipBlockPattern : nullptr))
      return byPattern(MatchSource::kCustomBlock, *p);
  }
  IndexHolder::ReadGuard g = index_.acquire();
  const IIndex* idx = g.get();
  if (idx) {
    if (!count || overflow) {
      // No custom rules, or an overlong/non-DNS name: keep the original lazy walk.
      size_t at = 0;
      if (forEachCandidate(name, len, [&](uint64_t h, size_t offset) {
            at = offset;
            return idx->contains(h);
          }))
        return decided(MatchSource::kMainList, at);
    } else {
      for (size_t i = 0; i < count; i++) {
        if (!idx->contains(hashes[i])) continue;
        size_t at = 0;  // candidate i starts after the i-th dot
        for (size_t dots = i; dots; at++)
          if (name[at] == '.') dots--;
        return decided(MatchSource::kMainList, at);
      }
    }
  }
  return MatchResult::kNone;
}

}  // namespace blocklist
