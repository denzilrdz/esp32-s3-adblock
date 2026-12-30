#pragma once
// The devices seen since boot, with their counters. One entry is one device: it is found by
// address for every lookup, and keeps its counters when the device gets another address, which
// shows when that address turns out to belong to the same hardware address (MAC).
//
// An address that turns out to belong to another device goes to that one. The entry that had it
// stays, with a stand-in address (0.x.y.z, which no client has) until its device asks again.
//
// Several devices behind one MAC (a repeater, a second router) look like one that changes its
// address all the time: back to the address before within an hour, or 3 changes in that time.
// From then on they are `shared`: one entry per address.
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

  // The last time the MAC was asked for.
  uint64_t checkedMs = 0;
  bool checked = false;
  uint8_t misses = 0;  // in a row

  // Address changes since `movedMs` minus the window.
  uint8_t moves = 0;
  uint32_t previousIp = 0;
  uint64_t movedMs = 0;
  bool compared = false;  // for the owner: with the address in the device list

  // When it had which address, for the query log.
  struct Past {
    uint32_t ip;
    uint64_t fromMs, untilMs;
  };
  static constexpr size_t kPast = 4;
  uint64_t sinceMs = 0;  // has its address since; 0 = as long as known
  Past past[kPast] = {};
  size_t pastCount = 0;

  bool hasAddress() const { return !ClientEntry::isStandIn(key.ip); }
  static bool isStandIn(uint32_t ip) { return *reinterpret_cast<const uint8_t*>(&ip) == 0; }
};

class ClientDirectory {
 public:
  static constexpr size_t kMax = 96;
  static constexpr uint64_t kMoveWindowMs = 60 * 60 * 1000;
  static constexpr uint8_t kMaxMoves = 3;  // this many in the window: shared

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
  // `ip` (obtained before) belongs to `mac` now. `shared`: known from elsewhere.
  Identified identify(uint32_t ip, const uint8_t (&mac)[6], bool shared, uint64_t nowMs);

  // Did the device keep its address long enough to call it its own?
  static bool settled(const ClientEntry& e, uint64_t nowMs) {
    return !e.moves || nowMs - e.movedMs >= kMoveWindowMs;
  }

  size_t count() const { return count_; }
  ClientEntry& at(size_t i) { return entries_[i]; }
  const ClientEntry& at(size_t i) const { return entries_[i]; }
  uint32_t evictions() const { return evictions_; }

 private:
  static void leave(ClientEntry& e, uint64_t nowMs);  // notes the address it had
  void erase(size_t i);
  void setIp(ClientEntry& e, uint32_t ip) { e.key.ip = ips_[&e - entries_] = ip; }

  uint32_t ips_[kMax] = {0};  // of the entries, side by side: searched for every query
  ClientEntry entries_[kMax];
  size_t count_ = 0;
  uint32_t evictions_ = 0;
  uint16_t standIns_ = 0;
};

}  // namespace clients
