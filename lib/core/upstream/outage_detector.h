#pragma once
// Is there any DNS provider that can be reached? Decides when lookups get old answers at once
// (ARCHITECTURE.md §7.4). Fed by the Forwarder, in its task only.
//
// The health of each upstream says it too, but late: with six encrypted ones, a second for each
// connect and three failures until one counts as down, after 20 to 60 s. So this looks at all of them
// together, since the last reply of any. It is an outage once a lookup has failed and
//  - connects to two upstreams have failed: no name can cause that, and no single lost packet, or
//  - two upstreams were silent, and then also for a name of our own (suspected(), onCheckSilent()).
//    Silence alone can be the fault of the names that were asked: their own servers may be dead, or
//  - every upstream is down.
// Only a valid reply ends it, or kEvidenceMs without a new failure: then nobody has tried. A finished
// TLS handshake doesn't: a provider that takes connections and never answers is no help.

#include <cstddef>
#include <cstdint>

namespace upstream {

class OutageDetector {
 public:
  static constexpr uint32_t kEvidenceMs = 30000;
  static constexpr uint32_t kSpreadMs = 1000;  // from the first failure to the last: no short Wi-Fi gap

  // `upstreams`: how many of them lookups normally use (the encrypted ones).
  explicit OutageDetector(size_t upstreams) : need_(upstreams < 2 ? 1 : 2) {}

  void onReply() { clear(); }
  void onHandshake() {
    if (!out_) clear();
  }
  void onConnectFailed(int u, uint64_t now) {
    onSilence(u, now);
    refused_ |= 1u << u;
    if (connects_ < 2) connects_++;
    decide();
  }
  // No reply to a query that had time for it, or its connection was closed.
  void onSilence(int u, uint64_t now) {
    if (any_ && now - lastMs_ >= kEvidenceMs) clear();
    if (!any_) firstMs_ = now;
    any_ = true;
    lastMs_ = now;
    silent_ |= 1u << u;
    decide();
  }
  void onAllDown(uint64_t now) {
    if (!any_) firstMs_ = now;
    any_ = out_ = true;
    lastMs_ = now;
  }
  // A lookup ended without an answer. Says nothing by itself: perhaps no upstream was tried for it.
  void onLookupFailed() {
    lookupFailed_ = any_;
    decide();
  }
  void onCheckSilent(int u, uint64_t now) {
    out_ |= suspected(now);
    onSilence(u, now);
  }

  bool suspected(uint64_t now) const {
    return lookupFailed_ && count(silent_) >= need_ && now - lastMs_ < kEvidenceMs;
  }
  bool outage(uint64_t now) const { return out_ && now - lastMs_ < kEvidenceMs; }

 private:
  static uint8_t count(uint32_t bits) {
    uint8_t n = 0;
    for (; bits; bits &= bits - 1) n++;
    return n;
  }
  void clear() {
    any_ = out_ = lookupFailed_ = false;
    silent_ = refused_ = 0;
    connects_ = 0;
  }
  void decide() {
    if (lookupFailed_ && lastMs_ - firstMs_ >= kSpreadMs && connects_ >= 2 && count(refused_) >= need_)
      out_ = true;
  }

  uint8_t need_;
  bool any_ = false, out_ = false, lookupFailed_ = false;
  uint8_t connects_ = 0;
  uint32_t silent_ = 0, refused_ = 0;  // upstreams, as bits
  uint64_t firstMs_ = 0, lastMs_ = 0;
};

}  // namespace upstream
