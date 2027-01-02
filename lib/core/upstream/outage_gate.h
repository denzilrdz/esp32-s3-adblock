#pragma once
// What happens to a lookup that has no fresh answer in the cache (RFC 8767, ARCHITECTURE.md §7.4).
// src/tasks/dns_service.cpp and test/test_stale both use this code.
//
// During an outage it gets its old answer at once and goes upstream all the same, exactly as it would
// without one. So the forwarder sees the same lookups with this feature and without it, and finds the
// end of an outage as soon. A name whose own server is dead can't hold up the others.
//
// dns_up writes the state (Forwarder::unreachable()), dns_io and dns_tcp read it without a lock.

#include <atomic>
#include <cstddef>

#include "upstream/forwarder.h"

namespace upstream {

class OutageGate {
 public:
  // The setting. Off: no old answer at all, not even after a failed lookup.
  void setEnabled(bool on) { enabled_.store(on); }
  bool enabled() const { return enabled_.load(); }

  void update(bool unreachable) { unreachable_.store(unreachable); }
  bool open() const { return enabled() && unreachable_.load(); }

  // old()           writes the last answer known and returns its length, 0 = there is none
  // send(answered)  hands the lookup to the forwarder; false = no room. `answered`: nobody waits for it
  // fail()          writes SERVFAIL and returns its length
  // Returns the length of the reply that goes out now, 0 = it comes later.
  template <typename Old, typename Send, typename Fail>
  size_t onMiss(Old old, Send send, Fail fail) const {
    const bool atOnce = open();
    size_t n = atOnce ? old() : 0;
    if (send(n > 0) || n) return n;
    if (!atOnce && enabled()) n = old();  // better than an error
    return n ? n : fail();
  }

  // The forwarder gave up on a lookup that a client waits for. An error that an upstream sent doesn't
  // come here and stays one: it may say that DNSSEC failed for the name.
  template <typename Old, typename Fail>
  size_t onFailure(Failure why, Old old, Fail fail) const {
    const size_t n = why == Failure::kNoAnswer && enabled() ? old() : 0;
    return n ? n : fail();
  }

 private:
  std::atomic<bool> enabled_{true};
  std::atomic<bool> unreachable_{false};
};

}  // namespace upstream
