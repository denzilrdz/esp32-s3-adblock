#pragma once
// May a lookup get an old answer right away, without waiting for the upstreams? (RFC 8767,
// ARCHITECTURE.md §7.4.)
//
// Yes only while Forwarder::unreachable(): every usable upstream is down and one of them failed in
// the last kEvidenceMs. The lookup then still goes upstream, one at a time (takeRefresh()), so the
// forwarder keeps probing and the first answer closes the gate again.
//
// dns_up writes the state, dns_io and dns_tcp read it without a lock.

#include <atomic>
#include <cstdint>

namespace upstream {

class OutageGate {
 public:
  // RFC 8767 §5: no new try for 30 s after a failed one. We do try, at least every
  // ForwarderConfig::outageProbeMs, so this only ends the use of what nobody has checked since.
  static constexpr uint32_t kEvidenceMs = 30000;

  // The setting. Off: no old answer at all, not even after a failed lookup.
  void setEnabled(bool on) { enabled_.store(on); }
  bool enabled() const { return enabled_.load(); }

  void update(bool unreachable) { unreachable_.store(unreachable); }
  bool open() const { return enabled() && unreachable_.load(); }

  // One lookup at a time goes upstream without a client that waits for it: false if one is out.
  // Whoever gets true calls refreshDone() in the end.
  bool takeRefresh() { return !refreshing_.exchange(true); }
  void refreshDone() { refreshing_.store(false); }

 private:
  std::atomic<bool> enabled_{true};
  std::atomic<bool> unreachable_{false};
  std::atomic<bool> refreshing_{false};
};

}  // namespace upstream
