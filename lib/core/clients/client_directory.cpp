#include "clients/client_directory.h"

#include <cstring>

namespace clients {

ClientEntry* ClientDirectory::find(uint32_t ip) {
  for (size_t i = 0; i < count_; i++)
    if (ips_[i] == ip) return &entries_[i];
  return nullptr;
}

ClientEntry& ClientDirectory::obtain(uint32_t ip, uint64_t nowMs) {
  if (ClientEntry* e = find(ip)) return *e;
  size_t slot = count_;
  if (count_ < kMax) {
    count_++;
  } else {
    slot = 0;
    for (size_t i = 1; i < kMax; i++)
      if (entries_[i].lastSeenMs < entries_[slot].lastSeenMs) slot = i;
    evictions_++;
  }
  ClientEntry& e = entries_[slot];
  e = ClientEntry{};
  setIp(e, ip);
  e.lastSeenMs = e.heldMs = nowMs;
  return e;
}

void ClientDirectory::leave(ClientEntry& e, uint64_t nowMs) {
  if (!e.hasAddress()) return;
  if (e.pastCount == ClientEntry::kPast) {
    memmove(e.past, e.past + 1, sizeof(e.past[0]) * (ClientEntry::kPast - 1));
    e.pastCount--;
  }
  e.past[e.pastCount++] = {e.key.ip, e.sinceMs, nowMs};
}

void ClientDirectory::erase(size_t i) {
  if (i == --count_) return;
  entries_[i] = entries_[count_];
  ips_[i] = ips_[count_];
}

void ClientDirectory::share(ClientEntry& e, uint64_t nowMs) {
  if (e.key.shared) return;
  e.key.shared = true;
  e.sharingEnded = false;
  e.sharedMs = nowMs;
  e.listRevision = 0;
}

bool ClientDirectory::endSharing(ClientEntry& e, uint64_t nowMs) {
  if (!e.key.shared || nowMs - e.sharedMs < kSharedEndsMs) return false;
  for (size_t i = 0; i < count_; i++) {
    const ClientEntry& o = entries_[i];
    if (&o != &e && o.key.sameMac(e.key) && nowMs - o.lastSeenMs < kSharedEndsMs) return false;
  }
  for (size_t i = 0; i < count_; i++) {
    ClientEntry& o = entries_[i];
    if (!o.key.sameMac(e.key)) continue;
    o.key.shared = false;
    if (&o != &e) o.key.hasMac = false;  // found out again when it asks
    o.sharingEnded = true;
    o.listRevision = 0;
  }
  return true;
}

// `d` turns up at `ip`: does it take turns between two addresses?
bool ClientDirectory::inTurns(ClientEntry& d, uint32_t ip, uint64_t nowMs) {
  if (!d.hasAddress()) return false;  // another device had taken its address: it wasn't elsewhere
  for (size_t i = d.pastCount; i-- > 0;) {
    const ClientEntry::Past& p = d.past[i];
    if (p.ip != ip) continue;
    return nowMs - p.untilMs <= kSharedWindowMs && repeats(d, {ip, d.key.ip, p.untilMs}, nowMs);
  }
  return false;
}

// Is this round trip one too many for a single device? Else it is noted.
bool ClientDirectory::repeats(ClientEntry& d, const ClientEntry::Trip& trip, uint64_t nowMs) {
  ClientEntry::Trip* oldest = &d.trips[0];
  size_t here = 0;
  for (ClientEntry::Trip& t : d.trips) {
    if (t.to && t.to != trip.to && nowMs - t.leftMs <= kSharedWindowMs) return true;  // both are back
    if (t.to == trip.to && nowMs - t.leftMs <= kTripsMs) {
      if (t.via == trip.via) return true;  // one of the two asks seldom
      here++;
    }
    if (t.leftMs < oldest->leftMs) oldest = &t;
  }
  if (here == ClientEntry::kTrips) return true;  // many that ask seldom
  *oldest = trip;
  return false;
}

ClientDirectory::Identified ClientDirectory::identify(uint32_t ip, const uint8_t (&mac)[6], uint64_t nowMs) {
  Identified r;
  ClientEntry* e = &obtain(ip, nowMs);
  DeviceKey key;
  key.ip = ip;
  memcpy(key.mac, mac, 6);
  key.hasMac = true;
  r.entry = e;
  if (e->key.sameMac(key)) return r;
  if (e->key.hasMac && !e->key.shared) {  // a shared entry goes by address, whoever is there
    leave(*e, nowMs);
    const uint16_t n = ++standIns_ ? standIns_ : ++standIns_;
    const uint8_t standIn[4] = {0, 1, static_cast<uint8_t>(n >> 8), static_cast<uint8_t>(n)};
    uint32_t none;
    memcpy(&none, standIn, 4);
    setIp(*e, none);
    e->sinceMs = nowMs;
    r.moves[0].from = ip;
    r.moves[0].to = none;
    e = &obtain(ip, nowMs);
    e->sinceMs = nowMs;
    r.entry = e;
  }

  ClientEntry* other = nullptr;
  for (size_t i = 0; i < count_; i++)
    if (entries_[i].key.sameMac(key)) other = &entries_[i];
  e->listRevision = 0;
  if (!other) {
    e->key = key;
    return r;
  }

  // The same device with a new address, or a second one behind the same MAC.
  ClientEntry& d = *other;
  if (d.key.shared || inTurns(d, ip, nowMs)) {
    share(d, nowMs);
    e->key = key;
    share(*e, nowMs);
    return r;
  }
  r.moves[1].from = d.key.ip;
  r.moves[1].to = ip;
  leave(d, e->heldMs);
  d.sinceMs = d.heldMs = e->heldMs;
  d.settled = false;
  d.blocked += e->blocked;
  d.allowed += e->allowed;
  d.lastSeenMs = nowMs;
  d.listRevision = 0;
  setIp(*e, 0);
  setIp(d, ip);
  erase(static_cast<size_t>(e - entries_));
  r.entry = find(ip);
  return r;
}

}  // namespace clients
