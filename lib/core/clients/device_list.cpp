#include "clients/device_list.h"

#include <cstdio>
#include <cstring>
#include <initializer_list>
#include <new>

#include "clients/device_ties.h"

namespace clients {

using namespace ties;

namespace {

bool nextLine(const char* text, size_t len, size_t& at, Field& line) {
  if (at >= len) return false;
  const void* nl = memchr(text + at, '\n', len - at);
  const size_t end = nl ? static_cast<size_t>(static_cast<const char*>(nl) - text) : len;
  line = {text + at, end - at};
  at = end + 1;
  return true;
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

DeviceList::Changed DeviceList::learn(const DeviceKey& seen, bool settled, bool tieBans) {
  Changed c;
  if (!seen.hasMac) return c;
  c.bans = learnIn(bans_, banCount_, seen, settled, tieBans);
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

bool DeviceList::parseBans(const char* text, size_t len) {
  banCount_ = 0;
  bool all = true;
  size_t at = 0;
  Field line;
  while (nextLine(text, len, at, line)) {
    const auto space = [](char c) { return c == ' ' || c == '\t' || c == '\r'; };
    while (line.len && space(line.text[0])) line = {line.text + 1, line.len - 1};
    while (line.len && space(line.text[line.len - 1])) line.len--;
    if (!line.len) continue;
    DeviceTie t;
    if (line.text[0] != '#') {
      all &= parseIp(line.text, line.len, t.madeFor) && readBan(t, true);
      continue;
    }
    line = {line.text + 1, line.len - 1};
    all &= parseTie(line, t) && readBan(t, false);
  }
  return finishBans() && all;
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

bool DeviceList::parseNames(const char* text, size_t len) {
  nameCount_ = 0;
  bool all = true;
  size_t at = 0;
  Field line, type;
  while (nextLine(text, len, at, line)) {
    NameEntry e;
    size_t n = 0;
    if (!line.len) continue;
    if (!parseTie(line, e) || !nextField(line, type)) {
      all = false;
      continue;
    }
    // A type of newer firmware: the name counts.
    if (!type.is("-") && !parseDeviceType(type.text, type.len, e.type)) e.type = DeviceType::kOther;
    if (!parseSavedDeviceName(line.text, line.len, e.name, n)) {
      all = false;
      continue;
    }
    e.nameLen = static_cast<uint8_t>(n);
    all &= readName(e);
  }
  return all;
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
