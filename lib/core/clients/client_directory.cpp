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
  e.lastSeenMs = nowMs;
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

ClientDirectory::Identified ClientDirectory::identify(uint32_t ip, const uint8_t (&mac)[6], bool shared,
                                                      uint64_t nowMs) {
  Identified r;
  ClientEntry* e = &obtain(ip, nowMs);
  DeviceKey key;
  key.ip = ip;
  memcpy(key.mac, mac, 6);
  key.hasMac = true;
  if (e->key.sameMac(key)) {
    if (shared) e->key.shared = true;
    r.entry = e;
    return r;
  }
  const bool takenOver = e->key.hasMac;
  if (takenOver) {
    leave(*e, nowMs);
    const uint16_t n = ++standIns_ ? standIns_ : ++standIns_;
    const uint8_t standIn[4] = {0, 1, static_cast<uint8_t>(n >> 8), static_cast<uint8_t>(n)};
    uint32_t none;
    memcpy(&none, standIn, 4);
    setIp(*e, none);
    e->sinceMs = nowMs;
    r.moves[0].from = ip;
    r.moves[0].to = e->key.ip;
    e = &obtain(ip, nowMs);
    e->sinceMs = nowMs;
  }

  size_t other = kMax;
  for (size_t i = 0; i < count_; i++) {
    if (!entries_[i].key.sameMac(key)) continue;
    shared |= entries_[i].key.shared;
    other = i;
  }
  key.shared = shared;
  e->listRevision = 0;
  if (other == kMax || shared) {
    e->key = key;
    r.entry = e;
    return r;
  }

  // The same device with a new address, or a second one behind the same MAC.
  ClientEntry& d = entries_[other];
  if (settled(d, nowMs)) d.moves = 0;
  if (d.hasAddress() && d.moves && (d.previousIp == ip || d.moves + 1 >= kMaxMoves)) {
    d.key.shared = key.shared = true;
    d.listRevision = 0;
    e->key = key;
    r.entry = e;
    return r;
  }
  r.moves[1].from = d.key.ip;
  r.moves[1].to = ip;
  if (d.hasAddress()) {
    d.moves++;
    d.previousIp = d.key.ip;
    d.movedMs = nowMs;
  }
  leave(d, nowMs);
  d.sinceMs = nowMs;
  d.blocked += e->blocked;
  d.allowed += e->allowed;
  d.lastSeenMs = nowMs;
  d.checkedMs = nowMs;
  d.checked = true;
  d.misses = 0;
  d.listRevision = 0;
  setIp(*e, 0);
  setIp(d, ip);
  erase(static_cast<size_t>(e - entries_));
  r.entry = find(ip);
  return r;
}

}  // namespace clients
