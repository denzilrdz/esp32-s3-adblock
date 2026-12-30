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

// "-" = unknown.
bool parseKey(const Field& mac, const Field& ip, DeviceKey& k) {
  k = DeviceKey{};
  if (!mac.is("-") && !(k.hasMac = parseMac(mac.text, mac.len, k.mac))) return false;
  if (!ip.is("-") && (!parseIp(ip.text, ip.len, k.ip) || !k.ip)) return false;
  return k.hasMac || k.ip;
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

void keyText(const DeviceKey& k, char (&mac)[18], char (&ip)[16]) {
  memcpy(mac, "-", 2);
  memcpy(ip, "-", 2);
  if (k.hasMac) formatMac(k.mac, mac);
  if (k.ip) formatIp(k.ip, ip);
}

}  // namespace

bool DeviceKey::sameMac(const DeviceKey& o) const {
  return hasMac && o.hasMac && memcmp(mac, o.mac, 6) == 0;
}

size_t DeviceList::bans() const {
  size_t n = 0;
  for (size_t i = 0; i < count_; i++) n += records_[i].banned;
  return n;
}

size_t DeviceList::named() const {
  size_t n = 0;
  for (size_t i = 0; i < count_; i++) n += records_[i].named();
  return n;
}

int DeviceList::match(const DeviceKey& k) const {
  int byAddress = -1, lastKnown = -1;
  for (size_t i = 0; i < count_; i++) {
    const DeviceKey& r = records_[i].key;
    const bool sameIp = r.ip && r.ip == k.ip;
    if (r.sameMac(k)) {
      if (sameIp || !(r.shared || k.shared)) return static_cast<int>(i);
    } else if (sameIp && !r.hasMac) {
      byAddress = static_cast<int>(i);
    } else if (sameIp && !k.hasMac) {
      lastKnown = static_cast<int>(i);
    }
  }
  return byAddress >= 0 ? byAddress : lastKnown;
}

bool DeviceList::shared(const uint8_t* mac) const {
  for (size_t i = 0; i < count_; i++) {
    const DeviceKey& r = records_[i].key;
    if (r.shared && memcmp(r.mac, mac, 6) == 0) return true;
  }
  return false;
}

DeviceRecord* DeviceList::obtain(const DeviceKey& k) {
  const int i = match(k);
  if (i >= 0) return &records_[i];
  if (count_ == kMax) return nullptr;
  DeviceRecord& r = records_[count_++];
  r = DeviceRecord{};
  r.key = k;
  return &r;
}

void DeviceList::eraseIfEmpty(size_t i) {
  if (records_[i].banned || records_[i].named()) return;
  if (i != --count_) records_[i] = records_[count_];
}

bool DeviceList::ban(const DeviceKey& k) {
  if (banned(k)) return true;
  DeviceRecord* r = bans() < kMaxBans ? obtain(k) : nullptr;
  if (!r) return false;
  r->banned = true;
  return true;
}

bool DeviceList::tieBan(const DeviceKey& k) {
  const int i = match(k);
  if (i < 0 || !records_[i].banned || records_[i].key.hasMac) return ban(k);
  records_[i].key = k;
  return true;
}

void DeviceList::unban(const DeviceKey& k) {
  int i;
  while ((i = match(k)) >= 0 && records_[i].banned) {
    records_[i].banned = false;
    eraseIfEmpty(static_cast<size_t>(i));
  }
}

bool DeviceList::name(const DeviceKey& k, const char* name, size_t len, DeviceType type) {
  const int i = match(k);
  const bool remove = !len && type == DeviceType::kNone;
  if (i < 0 && remove) return true;
  if (!remove && (i < 0 || !records_[i].named()) && named() >= kMaxNamed) return false;
  DeviceRecord* r = obtain(k);
  if (!r) return false;
  if (len > kMaxNameBytes) len = 0;  // callers pass what parseDeviceName() made
  memcpy(r->name, name, len);
  r->name[len] = 0;
  r->nameLen = static_cast<uint8_t>(len);
  r->type = type;
  eraseIfEmpty(static_cast<size_t>(r - records_));
  return true;
}

void DeviceList::takeBans(const DeviceList& from) {
  for (size_t i = count_; i-- > 0;) {
    records_[i].banned = false;
    eraseIfEmpty(i);
  }
  for (size_t i = 0; i < from.count_; i++)
    if (from.records_[i].banned) ban(from.records_[i].key);
}

void DeviceList::takeNames(const DeviceList& from) {
  for (size_t i = count_; i-- > 0;) {
    records_[i].nameLen = 0;
    records_[i].name[0] = 0;
    records_[i].type = DeviceType::kNone;
    eraseIfEmpty(i);
  }
  for (size_t i = 0; i < from.count_; i++) {
    const DeviceRecord& r = from.records_[i];
    if (r.named()) name(r.key, r.name, r.nameLen, r.type);
  }
}

void DeviceList::mergeInto(size_t from, size_t to) {
  DeviceRecord& f = records_[from];
  DeviceRecord& t = records_[to];
  t.banned |= f.banned;
  if (!t.named()) {
    memcpy(t.name, f.name, sizeof(t.name));
    t.nameLen = f.nameLen;
    t.type = f.type;
  }
  f = DeviceRecord{};
  eraseIfEmpty(from);
}

DeviceList::Changed DeviceList::learn(const DeviceKey& seen, bool settled) {
  Changed c;
  const auto note = [&c](const DeviceRecord& r) {
    c.bans |= r.banned;
    c.names |= r.named();
  };
  if (!seen.hasMac) return c;
  int own = -1, byAddress = -1;
  for (size_t i = 0; i < count_; i++) {
    DeviceRecord& r = records_[i];
    const bool sameIp = seen.ip && r.key.ip == seen.ip;
    if (!r.key.hasMac) {
      if (sameIp) byAddress = static_cast<int>(i);
    } else if (!r.key.sameMac(seen)) {
      if (sameIp && !r.key.shared) {  // another device has that address now
        r.key.ip = 0;
        note(r);
      }
    } else {
      if (seen.shared && !r.key.shared) {
        r.key.shared = true;
        if (!r.key.ip) r.key.ip = seen.ip;
        note(r);
      } else if (!r.key.shared && settled && seen.ip && !sameIp) {
        r.key.ip = seen.ip;
        note(r);
      }
      if (!r.key.shared || r.key.ip == seen.ip) own = static_cast<int>(i);
    }
  }
  if (byAddress >= 0) {
    note(records_[byAddress]);
    if (own >= 0)
      mergeInto(static_cast<size_t>(byAddress), static_cast<size_t>(own));
    else
      records_[byAddress].key = seen;
  }
  return c;
}

void DeviceList::parseBans(const char* text, size_t len) {
  count_ = 0;
  size_t at = 0;
  Field line, mac, ip, flag;
  while (nextLine(text, len, at, line)) {
    const auto space = [](char c) { return c == ' ' || c == '\t' || c == '\r'; };
    while (line.len && space(line.text[0])) line = {line.text + 1, line.len - 1};
    while (line.len && space(line.text[line.len - 1])) line.len--;
    DeviceKey k;
    if (!line.len) continue;
    if (line.text[0] != '#') {
      if (parseIp(line.text, line.len, k.ip) && k.ip) ban(k);
      continue;
    }
    line = {line.text + 1, line.len - 1};
    if (!nextField(line, mac) || !nextField(line, ip) || !parseKey(mac, ip, k) || !k.hasMac) continue;
    k.shared = nextField(line, flag) && flag.is("shared") && k.ip;
    tieBan(k);  // the line above with its address was for older firmware
  }
}

size_t DeviceList::serializeBans(char* out, size_t cap) const {
  Lines lines{out, cap};
  char mac[18], ip[16], line[64];
  for (size_t i = 0; i < count_; i++) {
    if (!records_[i].banned || !records_[i].key.ip) continue;
    formatIp(records_[i].key.ip, ip);
    lines.add(line, snprintf(line, sizeof(line), "%s\n", ip));
  }
  for (size_t i = 0; i < count_; i++) {
    const DeviceRecord& r = records_[i];
    if (!r.banned || !r.key.hasMac) continue;
    keyText(r.key, mac, ip);
    lines.add(line, snprintf(line, sizeof(line), "#%s %s%s\n", mac, ip, r.key.shared ? " shared" : ""));
  }
  return lines.used;
}

void DeviceList::parseNames(const char* text, size_t len) {
  count_ = 0;
  size_t at = 0;
  Field line, mac, ip, flag, type;
  while (nextLine(text, len, at, line)) {
    DeviceKey k;
    if (!nextField(line, mac) || !nextField(line, ip) || !nextField(line, flag) || !nextField(line, type))
      continue;
    if (!parseKey(mac, ip, k)) continue;
    k.shared = flag.is("shared") && k.hasMac && k.ip;
    DeviceType t = DeviceType::kNone;
    // A type of newer firmware: the name counts.
    if (!type.is("-") && !parseDeviceType(type.text, type.len, t)) t = DeviceType::kOther;
    char name[kMaxNameBytes + 1];
    size_t n;
    if (!parseDeviceName(line.text, line.len, name, n) || match(k) >= 0) continue;
    this->name(k, name, n, t);
  }
}

size_t DeviceList::serializeNames(char* out, size_t cap) const {
  Lines lines{out, cap};
  char mac[18], ip[16], line[kMaxNameBytes + 64];
  for (size_t i = 0; i < count_; i++) {
    const DeviceRecord& r = records_[i];
    if (!r.named()) continue;
    keyText(r.key, mac, ip);
    const char* type = deviceTypeName(r.type);
    lines.add(line, snprintf(line, sizeof(line), "%s %s %s %s %s\n", mac, ip, r.key.shared ? "shared" : "-",
                             *type ? type : "-", r.name));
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
