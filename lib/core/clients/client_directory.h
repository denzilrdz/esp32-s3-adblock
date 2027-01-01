#pragma once
// The devices seen since boot, with their counters. One entry is one device: it is found by
// address for every lookup, and keeps its counters when the device gets another address, which
// shows when that address turns out to belong to the same hardware address (MAC).
//
// An address that turns out to belong to another device goes to that one. The entry that had it
// stays, with a stand-in address (0.x.y.z, which no client has) until its device asks again.
//
// Several devices behind one MAC (a repeater, a second router) look like one that changes its
// address all the time. They are `shared`, with one entry per address, once two addresses are in
// use at the same time: both were left and came back within kSharedWindowMs (A, B, A, B). If one
// of them asks seldom, by the time it is back the other has been there for longer than that. So
// the same short round trip (A, B, A) twice within kTripsMs counts too, or more than kTrips to
// one address. A device that only changes its address, even a few times and back again, doesn't
// do that. It can end when only one of the addresses was used for kSharedEndsMs (the owner decides).
//
// Fixed memory; when full the device not seen for longest is forgotten. Not thread-safe
// (DeviceStore locks).

#include <cstddef>
#include <cstdint>

#include "clients/device_list.h"

namespace clients {

struct ClientEntry {
  DeviceKey key;  // the address now; a stand-in while unknown
  uint32_t blocked = 0, allowed = 0;
  uint64_t lastSeenMs = 0;

  // For the owner: what the device list says, as of `listRevision`.
  bool banned = false;
  uint32_t listRevision = 0;
  // And its profile, as of `profilesRevision`.
  uint8_t profile = 0;
  uint32_t profilesRevision = 0;

  // The last time the MAC was asked for.
  uint64_t checkedMs = 0;
  bool checked = false;
  uint8_t misses = 0;  // in a row

  uint64_t heldMs = 0;   // the first lookup from the address it has now
  bool settled = false;  // for the owner: it had it for kSettledMs, and the device list knows

  // Short round trips: left `to` at `leftMs`, and came back to it from `via` soon.
  struct Trip {
    uint32_t to = 0, via = 0;
    uint64_t leftMs = 0;
  };
  static constexpr size_t kTrips = 4;
  Trip trips[kTrips];
  uint64_t sharedMs = 0;      // `key.shared` since
  bool sharingEnded = false;  // it was shared, and isn't any more

  // When it had which address, for the query log.
  struct Past {
    uint32_t ip;
    uint64_t fromMs, untilMs;
  };
  static constexpr size_t kPast = 7;  // enough to see several devices take turns
  uint64_t sinceMs = 0;               // has its address since; 0 = as long as known
  Past past[kPast] = {};
  size_t pastCount = 0;

  bool hasAddress() const { return !ClientEntry::isStandIn(key.ip); }
  static bool isStandIn(uint32_t ip) { return *reinterpret_cast<const uint8_t*>(&ip) == 0; }
};

class ClientDirectory {
 public:
  static constexpr size_t kMax = 96;
  static constexpr uint64_t kSharedWindowMs = 10 * 60 * 1000;
  static constexpr uint64_t kSharedEndsMs = 24 * 60 * 60 * 1000;
  static constexpr uint64_t kTripsMs = 24 * 60 * 60 * 1000;
  static constexpr uint64_t kSettledMs = 60 * 60 * 1000;

  // Counters elsewhere that go by address follow: first `from`, then `to`.
  struct Move {
    uint32_t from = 0, to = 0;  // the same: nothing moved
  };
  struct Identified {
    ClientEntry* entry = nullptr;
    Move moves[2];  // in this order
  };

  ClientEntry* find(uint32_t ip);
  // Adds it if needed, seen now.
  ClientEntry& obtain(uint32_t ip, uint64_t nowMs);
  // `ip` (obtained before) belongs to `mac` now.
  Identified identify(uint32_t ip, const uint8_t (&mac)[6], uint64_t nowMs);
  static void share(ClientEntry& e, uint64_t nowMs);
  // Is `e`, shared, the only one left with its MAC? Then it is one device again.
  bool endSharing(ClientEntry& e, uint64_t nowMs);

  size_t count() const { return count_; }
  ClientEntry& at(size_t i) { return entries_[i]; }
  const ClientEntry& at(size_t i) const { return entries_[i]; }
  uint32_t evictions() const { return evictions_; }

 private:
  static void leave(ClientEntry& e, uint64_t nowMs);  // notes the address it had
  static bool inTurns(ClientEntry& d, uint32_t ip, uint64_t nowMs);
  static bool repeats(ClientEntry& d, const ClientEntry::Trip& trip, uint64_t nowMs);
  void erase(size_t i);
  void setIp(ClientEntry& e, uint32_t ip) { e.key.ip = ips_[&e - entries_] = ip; }

  uint32_t ips_[kMax] = {0};  // of the entries, side by side: searched for every query
  ClientEntry entries_[kMax];
  size_t count_ = 0;
  uint32_t evictions_ = 0;
  uint16_t standIns_ = 0;
};

}  // namespace clients
