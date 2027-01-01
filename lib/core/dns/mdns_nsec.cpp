#include "dns/mdns_nsec.h"

#include <cstring>

#include "dns/name.h"
#include "util/bytes.h"

namespace dns {

namespace {

constexpr size_t kHeader = 12;
constexpr size_t kRecordHead = 10;  // type, class, TTL, data length
constexpr uint16_t kTypeA = 1;
constexpr uint16_t kTypeAaaa = 28;
constexpr uint16_t kTypeNsec = 47;
constexpr uint16_t kClassIn = 1;
constexpr uint16_t kCacheFlush = 0x8000;  // top bit of the class in mDNS
constexpr uint16_t kReplyBits = 0xFA0F;   // QR, opcode, TC, rcode
constexpr size_t kMaxPointer = 0x3FFF;

// "s3adblock" -> 9s3adblock5local0 in lower case. 0 if it isn't a single label.
size_t wireName(const char* host, uint8_t* out, size_t cap) {
  char text[kMaxLabel + sizeof(".local")];
  const size_t n = host ? strnlen(host, kMaxLabel + 1) : 0;
  if (n == 0 || n > kMaxLabel || memchr(host, '.', n)) return 0;
  for (size_t i = 0; i < n; i++) text[i] = static_cast<char>(asciiLower(static_cast<uint8_t>(host[i])));
  memcpy(text + n, ".local", sizeof(".local"));
  return encodeName(text, n + sizeof(".local") - 1, out, cap);
}

}  // namespace

size_t appendMdnsNsec(uint8_t* pkt, size_t len, size_t cap, const char* host) {
  uint8_t name[kMaxLabel + 8];
  const size_t nameLen = wireName(host, name, sizeof(name));
  if (nameLen == 0 || len < kHeader || cap < len || cap - len < kMdnsNsecBytes) return len;
  if ((util::readU16Be(pkt + 2) & kReplyBits) != 0x8000) return len;

  size_t off = kHeader;
  for (uint16_t i = util::readU16Be(pkt + 4); i > 0; i--) {
    off = skipName(pkt, len, off);
    if (off == 0 || len - off < 4) return len;
    off += 4;
  }

  size_t owner = 0;  // where the name of the A record is
  uint16_t cls = 0;
  uint32_t ttl = 0;
  const uint16_t additional = util::readU16Be(pkt + 10);
  const uint32_t records = uint32_t{util::readU16Be(pkt + 6)} + util::readU16Be(pkt + 8) + additional;
  for (uint32_t i = 0; i < records; i++) {
    const size_t start = off;
    off = skipName(pkt, len, off);
    if (off == 0 || len - off < kRecordHead) return len;
    const uint16_t type = util::readU16Be(pkt + off);
    const uint16_t c = util::readU16Be(pkt + off + 2);
    const uint32_t t = util::readU32Be(pkt + off + 4);
    const size_t dataLen = util::readU16Be(pkt + off + 8);
    off += kRecordHead;
    if (len - off < dataLen) return len;
    off += dataLen;
    if (!nameEquals(pkt, len, start, name, nameLen)) continue;
    if (type == kTypeAaaa || type == kTypeNsec) return len;
    if (type != kTypeA) continue;
    if (t == 0 || dataLen != 4 || (c & ~kCacheFlush) != kClassIn) return len;
    owner = start;
    cls = c;
    ttl = t;
  }
  if (owner == 0 || off != len || additional == 0xFFFF) return len;

  // Point at the name itself, not at another pointer. nameEquals() has followed them all.
  while ((pkt[owner] & 0xC0) == 0xC0) owner = util::readU16Be(pkt + owner) & kMaxPointer;
  if (owner < kHeader || owner > kMaxPointer) return len;
  const uint16_t pointer = static_cast<uint16_t>(0xC000 | owner);

  uint8_t* p = pkt + len;
  util::writeU16Be(p, pointer);
  util::writeU16Be(p + 2, kTypeNsec);
  util::writeU16Be(p + 4, cls);  // class and TTL like the address: they belong together
  util::writeU32Be(p + 6, ttl);
  util::writeU16Be(p + 10, 5);
  util::writeU16Be(p + 12, pointer);  // "next name": the same one, in mDNS
  p[14] = 0;                          // types 0-255 ...
  p[15] = 1;                          // ... in one byte of bits ...
  p[16] = 0x40;                       // ... with only type 1 (A) set
  util::writeU16Be(pkt + 10, static_cast<uint16_t>(additional + 1));
  return len + kMdnsNsecBytes;
}

}  // namespace dns
