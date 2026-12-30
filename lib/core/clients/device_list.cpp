#include "clients/device_list.h"

#include <cstdio>
#include <cstring>
#include <new>

namespace clients {

namespace {

struct Field {
  const char* text;
  size_t len;
  bool is(const char* s) const { return len == strlen(s) && memcmp(text, s, len) == 0; }
};

// Takes the next field up to one space off `line`. False: none left.
bool nextField(Field& line, Field& f) {
  if (!line.len) return false;
  const void* sp = memchr(line.text, ' ', line.len);
  f = {line.text, sp ? static_cast<size_t>(static_cast<const char*>(sp) - line.text) : line.len};
  const size_t used = f.len + (sp ? 1 : 0);
  line = {line.text + used, line.len - used};
  return true;
}

bool nextLine(const char* text, size_t len, size_t& at, Field& line) {
  if (at >= len) return false;
  const void* nl = memchr(text + at, '\n', len - at);
  const size_t end = nl ? static_cast<size_t>(static_cast<const char*>(nl) - text) : len;
  line = {text + at, end - at};
  at = end + 1;
  return true;
}

bool addressField(Field& line, uint32_t& ip) {
  Field f;
  if (!nextField(line, f)) return false;
  return f.is("-") || (parseIp(f.text, f.len, ip) && ip);
}

// What an entry must be for the rest to hold. False: it is tied to nothing.
bool normalise(DeviceTie& t) {
  if (!t.madeFor) t.madeFor = t.lastIp;
  if (!t.hasMac) {
    t.lastIp = t.madeFor;
    t.shared = false;
  }
  if (!t.madeFor) t.shared = false;  // found out again
  return t.hasMac || t.madeFor;
}

// MAC, last address, address it was made for, "shared"; "-" for each that isn't.
bool parseTie(Field& line, DeviceTie& t) {
  Field mac, shared;
  t = DeviceTie{};
  if (!nextField(line, mac)) return false;
  if (!mac.is("-") && !(t.hasMac = parseMac(mac.text, mac.len, t.mac))) return false;
  if (!addressField(line, t.lastIp) || !addressField(line, t.madeFor) || !nextField(line, shared))
    return false;
  t.shared = shared.is("shared");
  return normalise(t);
}

// Appends whole lines only.
struct Lines {
  char* out;
  size_t cap;
  size_t used = 0;
  void add(const char* line, int len) {
    if (len <= 0 || used + static_cast<size_t>(len) > cap) return;
    memcpy(out + used, line, static_cast<size_t>(len));
    used += static_cast<size_t>(len);
  }
};

int tieText(const DeviceTie& t, char (&out)[DeviceList::kBanLine]) {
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

void tieTo(DeviceTie& t, const DeviceKey& k) {
  t = DeviceTie{};
  memcpy(t.mac, k.mac, 6);
  t.hasMac = k.hasMac;
  t.shared = k.shared;
  t.madeFor = t.lastIp = k.ip;
  normalise(t);
}

template <typename Entry>
bool learnIn(Entry* list, size_t& count, const DeviceKey& k, bool settled) {
  bool changed = false;
  for (size_t i = 0; i < count; i++) {
    DeviceTie& t = list[i];
    if (!t.hasMac || t.shared) continue;
    if (!t.sameMac(k.mac)) {
      if (!k.ip || t.lastIp != k.ip) continue;
      t.lastIp = 0;  // another device has that address now
      changed = true;
    } else if (k.shared) {
      if (!t.madeFor) t.madeFor = k.ip;
      t.shared = t.madeFor != 0;
      changed |= t.shared;
    }
  }
  if (k.shared || !k.ip) return changed;
  const Match m = find(list, count, k);
  if (m.own >= 0) {
    DeviceTie& own = list[m.own];
    if (!own.madeFor) {
      own.madeFor = k.ip;
      changed = true;
    }
    if (own.lastIp != k.ip && (settled || !own.lastIp)) {
      own.lastIp = k.ip;
      changed = true;
    }
  } else if (m.address >= 0 && !list[m.address].hasMac) {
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

}  // namespace

bool deviceAddress(uint32_t ip) {
  const uint8_t first = *reinterpret_cast<const uint8_t*>(&ip);
  return first != 0 && first != 127;
}

bool DeviceKey::sameMac(const DeviceKey& o) const {
  return hasMac && o.hasMac && memcmp(mac, o.mac, 6) == 0;
}

bool DeviceTie::sameMac(const uint8_t* m) const {
  return hasMac && memcmp(mac, m, 6) == 0;
}

DeviceKey DeviceTie::key() const {
  DeviceKey k;
  k.ip = address();
  memcpy(k.mac, mac, 6);
  k.hasMac = hasMac;
  k.shared = shared;
  return k;
}

bool DeviceTie::sameDevice(const DeviceTie& o) const {
  if (byAddress() || o.byAddress()) return byAddress() == o.byAddress() && madeFor == o.madeFor;
  return sameMac(o.mac);
}

bool DeviceTie::sees(const DeviceKey& k) const {
  if (byAddress()) return k.ip == madeFor;
  return k.hasMac ? sameMac(k.mac) : k.ip && k.ip == lastIp;
}

int DeviceList::matchBan(const DeviceKey& k) const {
  return find(bans_, banCount_, k).best();
}

int DeviceList::matchName(const DeviceKey& k) const {
  return find(names_, nameCount_, k).best();
}

bool DeviceList::shared(const uint8_t* mac) const {
  for (size_t i = 0; i < banCount_; i++)
    if (bans_[i].shared && bans_[i].sameMac(mac)) return true;
  for (size_t i = 0; i < nameCount_; i++)
    if (names_[i].shared && names_[i].sameMac(mac)) return true;
  return false;
}

bool DeviceList::onlyFor(const uint8_t* mac, uint32_t ip) const {
  bool any = false;
  for (size_t i = 0; i < banCount_; i++) {
    if (!bans_[i].sameMac(mac)) continue;
    if (bans_[i].madeFor != ip) return false;
    any = true;
  }
  for (size_t i = 0; i < nameCount_ && !any; i++)
    if (names_[i].sameMac(mac) && names_[i].madeFor != ip) return false;
  return true;
}

// ---- edits --------------------------------------------------------------------------------

bool DeviceList::addBan(const DeviceKey& k) {
  const Match m = find(bans_, banCount_, k);
  if (m.own >= 0 || m.address >= 0) return true;
  if (banCount_ >= kMaxBans) return false;
  BanEntry& b = bans_[banCount_++];
  b = BanEntry{};
  tieTo(b, k);
  return true;
}

void DeviceList::unban(const DeviceKey& k) {
  for (bool first = true;; first = false) {
    const Match m = find(bans_, banCount_, k);
    const int i = m.own >= 0 ? m.own : m.address >= 0 ? m.address : first ? m.last : -1;
    if (i < 0) return;
    erase(bans_, banCount_, i);
  }
}

int DeviceList::nameToChange(const DeviceKey& k) const {
  const Match m = find(names_, nameCount_, k);
  if (m.own >= 0 || m.address < 0) return m.own;
  // One that goes by address and has another MAC stays for that device.
  return k.hasMac && names_[m.address].hasMac ? -1 : m.address;
}

bool DeviceList::setName(const DeviceKey& k, const char* name, size_t len, DeviceType type) {
  if (len > kMaxNameBytes) len = 0;  // callers pass what parseDeviceName() made
  const bool remove = !len && type == DeviceType::kNone;
  Match m = find(names_, nameCount_, k);
  while (remove && (m.own >= 0 || m.address >= 0)) {
    erase(names_, nameCount_, m.own >= 0 ? m.own : m.address);
    m = find(names_, nameCount_, k);
  }
  if (remove) return true;
  int i = nameToChange(k);
  if (i < 0) {
    if (nameCount_ >= kMaxNamed) return false;
    i = static_cast<int>(nameCount_++);
    names_[i] = NameEntry{};
    tieTo(names_[i], k);
  }
  NameEntry& e = names_[i];
  memcpy(e.name, name, len);
  e.name[len] = 0;
  e.nameLen = static_cast<uint8_t>(len);
  e.type = type;
  return true;
}

// ---- reading ------------------------------------------------------------------------------

bool DeviceList::readBan(const DeviceTie& t, bool plain, bool* skipped) {
  BanEntry b;
  static_cast<DeviceTie&>(b) = t;
  b.plain = plain;
  if (skipped) *skipped = false;
  for (uint32_t* ip : {&b.madeFor, &b.lastIp})
    if (!deviceAddress(*ip)) *ip = 0;
  if (!normalise(b)) {
    if (skipped) *skipped = true;
    return true;
  }
  for (size_t i = 0; i < banCount_; i++) {
    const BanEntry& o = bans_[i];
    if (o.plain == plain && o.hasMac == b.hasMac && o.sameDevice(b) && o.madeFor == b.madeFor) return true;
  }
  if (banCount_ == 2 * kMaxBans) return false;
  bans_[banCount_++] = b;
  return true;
}

bool DeviceList::finishBans() {
  size_t kept = 0;
  for (size_t i = 0; i < banCount_; i++) {
    bool drop = false;
    for (size_t j = 0; bans_[i].plain && j < banCount_ && !drop; j++)
      drop = !bans_[j].plain && bans_[j].address() == bans_[i].madeFor;
    if (!drop) bans_[kept++] = bans_[i];  // before i or at it: a plain one is never compared with
  }
  banCount_ = kept;
  for (size_t i = 0; i < banCount_; i++) bans_[i].plain = false;
  if (banCount_ <= kMaxBans) return true;
  banCount_ = kMaxBans;
  return false;
}

bool DeviceList::readName(const NameEntry& e) {
  NameEntry n = e;
  if (!normalise(n) || (!n.nameLen && n.type == DeviceType::kNone)) return true;
  for (size_t i = 0; i < nameCount_; i++)
    if (names_[i].hasMac == n.hasMac && names_[i].sameDevice(n) && names_[i].madeFor == n.madeFor)
      return true;
  if (nameCount_ == kMaxNamed) return false;
  names_[nameCount_++] = n;
  return true;
}

void DeviceList::takeBans(const DeviceList& from) {
  banCount_ = from.banCount_;
  for (size_t i = 0; i < banCount_; i++) bans_[i] = from.bans_[i];
}

void DeviceList::takeNames(const DeviceList& from) {
  nameCount_ = from.nameCount_;
  for (size_t i = 0; i < nameCount_; i++) names_[i] = from.names_[i];
}

DeviceList::Changed DeviceList::learn(const DeviceKey& seen, bool settled) {
  Changed c;
  if (!seen.hasMac) return c;
  c.bans = learnIn(bans_, banCount_, seen, settled);
  c.names = learnIn(names_, nameCount_, seen, settled);
  return c;
}

DeviceList::Changed DeviceList::endSharing(const uint8_t* mac) {
  Changed c;
  c.bans = endSharingIn(bans_, banCount_, mac);
  c.names = endSharingIn(names_, nameCount_, mac);
  return c;
}

// ---- files --------------------------------------------------------------------------------

void DeviceList::parseBans(const char* text, size_t len) {
  banCount_ = 0;
  size_t at = 0;
  Field line;
  while (nextLine(text, len, at, line)) {
    const auto space = [](char c) { return c == ' ' || c == '\t' || c == '\r'; };
    while (line.len && space(line.text[0])) line = {line.text + 1, line.len - 1};
    while (line.len && space(line.text[line.len - 1])) line.len--;
    if (!line.len) continue;
    DeviceTie t;
    if (line.text[0] != '#') {
      if (parseIp(line.text, line.len, t.madeFor)) readBan(t, true);
      continue;
    }
    line = {line.text + 1, line.len - 1};
    if (parseTie(line, t)) readBan(t, false);
  }
  finishBans();
}

bool DeviceList::needsOwnLine(const BanEntry& b) const {
  if (b.hasMac) return true;
  for (size_t i = 0; i < banCount_; i++)
    if (bans_[i].hasMac && bans_[i].address() == b.madeFor) return true;
  return false;
}

size_t DeviceList::serializeBans(char* out, size_t cap) const {
  Lines lines{out, cap};
  char ip[kIpText], tie[kBanLine], line[kBanLine + 2];
  for (size_t i = 0; i < banCount_; i++) {
    if (!bans_[i].address()) continue;
    formatIp(bans_[i].address(), ip);
    lines.add(line, snprintf(line, sizeof(line), "%s\n", ip));
  }
  for (size_t i = 0; i < banCount_; i++) {
    if (!needsOwnLine(bans_[i])) continue;
    tieText(bans_[i], tie);
    lines.add(line, snprintf(line, sizeof(line), "#%s\n", tie));
  }
  return lines.used;
}

void DeviceList::parseNames(const char* text, size_t len) {
  nameCount_ = 0;
  size_t at = 0;
  Field line, type;
  while (nextLine(text, len, at, line)) {
    NameEntry e;
    size_t n = 0;
    if (!parseTie(line, e) || !nextField(line, type)) continue;
    // A type of newer firmware: the name counts.
    if (!type.is("-") && !parseDeviceType(type.text, type.len, e.type)) e.type = DeviceType::kOther;
    if (!parseDeviceName(line.text, line.len, e.name, n)) continue;
    e.nameLen = static_cast<uint8_t>(n);
    readName(e);
  }
}

size_t DeviceList::serializeNames(char* out, size_t cap) const {
  Lines lines{out, cap};
  char tie[kBanLine], line[kBanLine + kMaxNameBytes + 16];
  for (size_t i = 0; i < nameCount_; i++) {
    const NameEntry& e = names_[i];
    const char* type = deviceTypeName(e.type);
    tieText(e, tie);
    lines.add(line, snprintf(line, sizeof(line), "%s %s %s\n", tie, *type ? type : "-", e.name));
  }
  return lines.used;
}

DeviceListPtr makeDeviceList(util::Memory memory) {
  void* p = memory.alloc ? memory.alloc(sizeof(DeviceList)) : nullptr;
  if (!p) return nullptr;
  const auto release = memory.release;
  return DeviceListPtr(new (p) DeviceList(), [release](DeviceList* l) {
    l->~DeviceList();
    release(l);
  });
}

}  // namespace clients
