#pragma once
// How an entry that the owner made for a device finds it again: for bans and names (device_list.h)
// and for the devices of a profile (family/profiles.h). An entry is a DeviceTie or derives from it.

#include <cstdio>
#include <cstring>

#include "clients/device_list.h"

namespace clients {
namespace ties {

struct Field {
  const char* text;
  size_t len;
  bool is(const char* s) const { return len == strlen(s) && memcmp(text, s, len) == 0; }
};

// Takes the next field up to one space off `line`. False: none left.
inline bool nextField(Field& line, Field& f) {
  if (!line.len) return false;
  const void* sp = memchr(line.text, ' ', line.len);
  f = {line.text, sp ? static_cast<size_t>(static_cast<const char*>(sp) - line.text) : line.len};
  const size_t used = f.len + (sp ? 1 : 0);
  line = {line.text + used, line.len - used};
  return true;
}

inline bool addressField(Field& line, uint32_t& ip) {
  Field f;
  if (!nextField(line, f)) return false;
  return f.is("-") || (parseIp(f.text, f.len, ip) && ip);
}

// What an entry must be for the rest to hold. False: it is tied to nothing.
inline bool normalise(DeviceTie& t) {
  if (!t.madeFor) t.madeFor = t.lastIp;
  if (!t.hasMac) {
    t.lastIp = t.madeFor;
    t.shared = false;
  }
  if (!t.madeFor) t.shared = false;  // found out again
  return t.hasMac || t.madeFor;
}

// MAC, last address, address it was made for, "shared"; "-" for each that isn't.
inline bool parseTie(Field& line, DeviceTie& t) {
  Field mac, shared;
  t = DeviceTie{};
  if (!nextField(line, mac)) return false;
  if (!mac.is("-") && !(t.hasMac = parseMac(mac.text, mac.len, t.mac))) return false;
  if (!addressField(line, t.lastIp) || !addressField(line, t.madeFor) || !nextField(line, shared))
    return false;
  t.shared = shared.is("shared");
  return normalise(t);
}

inline int tieText(const DeviceTie& t, char (&out)[DeviceList::kBanLine]) {
  char mac[kMacText] = "-", last[kIpText] = "-", made[kIpText] = "-";
  if (t.hasMac) formatMac(t.mac, mac);
  if (t.lastIp) formatIp(t.lastIp, last);
  if (t.madeFor) formatIp(t.madeFor, made);
  return snprintf(out, sizeof(out), "%s %s %s %s", mac, last, made, t.shared ? "shared" : "-");
}

// The best entry of a list for a device.
struct Match {
  int own = -1;      // by its MAC
  int address = -1;  // goes by this address
  int last = -1;     // of another MAC, which was here last
  int best() const { return own >= 0 ? own : address >= 0 ? address : last; }
};

template <typename Entry>
Match find(const Entry* list, size_t count, const DeviceKey& k) {
  Match m;
  for (size_t i = 0; i < count; i++) {
    const DeviceTie& t = list[i];
    const bool here = t.madeFor && t.madeFor == k.ip;
    if (k.hasMac && t.sameMac(k.mac)) {
      if (here || (m.own < 0 && !t.shared && !k.shared)) m.own = static_cast<int>(i);
    } else if (t.byAddress()) {
      if (here) m.address = static_cast<int>(i);
    } else if (!k.hasMac && k.ip && t.lastIp == k.ip) {
      m.last = static_cast<int>(i);
    }
  }
  return m;
}

template <typename Entry>
void erase(Entry* list, size_t& count, int i) {
  if (static_cast<size_t>(i) != --count) list[i] = list[count];
}

inline void tieTo(DeviceTie& t, const DeviceKey& k) {
  t = DeviceTie{};
  memcpy(t.mac, k.mac, 6);
  t.hasMac = k.hasMac;
  t.shared = k.shared;
  t.madeFor = t.lastIp = k.ip;
  normalise(t);
}

// What was found out about a device with a known MAC: DeviceList::learn(). True: something is new.
// `dry`: only says whether.
template <typename Entry>
bool learnIn(Entry* list, size_t count, const DeviceKey& k, bool settled, bool dry = false) {
  bool changed = false;
  for (size_t i = 0; i < count; i++) {
    DeviceTie& t = list[i];
    if (!t.hasMac || t.shared) continue;
    if (!t.sameMac(k.mac)) {
      if (!k.ip || t.lastIp != k.ip) continue;
      changed = true;
      if (dry) return true;
      t.lastIp = 0;  // another device has that address now
    } else if (k.shared) {
      if (!t.madeFor && !k.ip) continue;
      changed = true;
      if (dry) return true;
      if (!t.madeFor) t.madeFor = k.ip;
      t.shared = true;
    }
  }
  if (k.shared || !k.ip) return changed;
  const Match m = find(list, count, k);
  if (m.own >= 0) {
    DeviceTie& own = list[m.own];
    const bool first = !own.madeFor, moved = own.lastIp != k.ip && (settled || !own.lastIp);
    if (dry || (!first && !moved)) return changed || first || moved;
    if (first) own.madeFor = k.ip;
    if (moved) own.lastIp = k.ip;
    changed = true;
  } else if (m.address >= 0 && !list[m.address].hasMac) {
    if (dry) return true;
    DeviceTie& t = list[m.address];
    memcpy(t.mac, k.mac, 6);
    t.hasMac = changed = true;
  }
  return changed;
}

template <typename Entry>
bool endSharingIn(Entry* list, size_t count, const uint8_t* mac) {
  bool changed = false;
  for (size_t i = 0; i < count; i++) {
    if (!list[i].shared || !list[i].sameMac(mac)) continue;
    list[i].shared = false;
    changed = true;
  }
  return changed;
}

}  // namespace ties
}  // namespace clients
