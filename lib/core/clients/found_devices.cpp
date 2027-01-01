#include "clients/found_devices.h"

#include <cstdio>
#include <cstring>

namespace clients {

namespace {

// Up to the next space, which is skipped. False: there is none.
bool field(const char*& at, const char* end, const char*& text, size_t& len) {
  const char* space = static_cast<const char*>(memchr(at, ' ', static_cast<size_t>(end - at)));
  if (!space) return false;
  text = at;
  len = static_cast<size_t>(space - at);
  at = space + 1;
  return true;
}

bool number(const char* text, size_t len, uint8_t& out) {
  if (!len || len > 2) return false;
  out = 0;
  for (size_t i = 0; i < len; i++) {
    if (text[i] < '0' || text[i] > '9') return false;
    out = static_cast<uint8_t>(out * 10 + (text[i] - '0'));
  }
  return true;
}

bool parseLine(const char* at, const char* end, Hint& out) {
  const char* text;
  size_t len;
  uint8_t from, rank;
  if (!field(at, end, text, len) || !parseMac(text, len, out.mac)) return false;
  if (!field(at, end, text, len) || !number(text, len, rank)) return false;
  if (!field(at, end, text, len) || !number(text, len, from)) return false;
  if (from > static_cast<uint8_t>(TypeFrom::kService) || !field(at, end, text, len)) return false;
  if (!(len == 1 && *text == '-') && !parseDeviceType(text, len, out.type)) return false;
  if (!parseSavedDeviceName(at, static_cast<size_t>(end - at), out.name, len)) return false;
  out.nameLen = static_cast<uint8_t>(len);
  out.nameRank = rank;
  out.typeFrom = static_cast<TypeFrom>(from);
  return (len != 0) == (rank != 0) && (out.type != DeviceType::kNone) == (from != 0) && (rank || from);
}

}  // namespace

const FoundDevice* FoundDevices::find(const uint8_t* mac) const {
  for (size_t i = 0; i < count_; i++)
    if (memcmp(entries_[i].mac, mac, 6) == 0) return &entries_[i];
  return nullptr;
}

void FoundDevices::removeOldest(bool client) {
  FoundDevice* e = nullptr;
  for (size_t i = 0; i < count_; i++)
    if (entries_[i].client == client && (!e || entries_[i].heard < e->heard)) e = &entries_[i];
  if (!e) return;
  *e = entries_[--count_];
  clients_ -= client;  // what comes in its place counts as a change
}

void FoundDevices::learn(const Hint& h, bool client) {
  if (!h.nameLen && h.type == DeviceType::kNone) return;
  if (client) markClient(h.mac);
  FoundDevice* e = get(h.mac);
  if (!e) {
    if (client && clients_ == kMaxClients) removeOldest(true);
    if (count_ == kMax) removeOldest(false);  // there is one: clients can't have all places
    e = &entries_[count_++];
    *e = FoundDevice{};
    memcpy(e->mac, h.mac, 6);
    e->client = client;
    clients_ += client;
  }
  e->heard = ++heard_;
  bool changed = false, anew = false;
  if (h.nameLen && h.nameRank >= e->nameRank) {
    if (h.nameLen != e->nameLen || memcmp(h.name, e->name, h.nameLen) != 0) {
      if (h.nameRank == e->nameRank) {
        Hint old;  // what the old name told, and not another source
        guessByWords(e->name, e->nameLen, TypeFrom::kWord, old);
        anew = e->typeFrom == h.typeFrom || (e->typeFrom == TypeFrom::kWord && old.type == e->type);
      }
      memcpy(e->name, h.name, h.nameLen);
      e->name[h.nameLen] = 0;
      e->nameLen = h.nameLen;
      changed = true;
    }
    changed |= h.nameRank != e->nameRank;
    e->nameRank = h.nameRank;
  }
  if (h.typeFrom > e->typeFrom || anew) {
    changed |= h.type != e->type || h.typeFrom != e->typeFrom;
    e->type = h.type;
    e->typeFrom = h.typeFrom;
  }
  if (changed && e->client) revision_++;
}

void FoundDevices::markClient(const uint8_t* mac) {
  const FoundDevice* known = find(mac);
  if (!known || known->client) return;
  if (clients_ == kMaxClients) removeOldest(true);
  get(mac)->client = true;  // removeOldest() may have moved it
  clients_++;
  revision_++;
}

void FoundDevices::clear() {
  count_ = clients_ = 0;
  revision_++;
}

void FoundDevices::parse(const char* text, size_t len) {
  clear();
  const char* const end = text + len;
  while (text < end) {
    const char* stop = static_cast<const char*>(memchr(text, '\n', static_cast<size_t>(end - text)));
    if (!stop) return;  // cut off
    Hint h;
    if (parseLine(text, stop, h) && !find(h.mac)) learn(h, true);
    text = stop + 1;
  }
}

size_t FoundDevices::serialize(char* out, size_t cap) const {
  size_t used = 0;
  uint32_t after = 0;
  for (size_t n = 0; n < count_; n++) {
    const FoundDevice* e = nullptr;
    for (size_t i = 0; i < count_; i++)
      if (entries_[i].heard > after && (!e || entries_[i].heard < e->heard)) e = &entries_[i];
    if (!e) break;
    after = e->heard;
    if (!e->client) continue;
    char mac[kMacText];
    formatMac(e->mac, mac);
    const char* type = deviceTypeName(e->type);
    const int w = snprintf(out + used, cap - used, "%s %u %u %s %s\n", mac, unsigned{e->nameRank},
                           static_cast<unsigned>(e->typeFrom), *type ? type : "-", e->name);
    if (w < 0 || static_cast<size_t>(w) >= cap - used) break;
    used += static_cast<size_t>(w);
  }
  return used;
}

}  // namespace clients
