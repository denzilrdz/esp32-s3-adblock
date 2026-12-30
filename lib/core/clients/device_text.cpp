#include "clients/device_text.h"

#include <cstdio>
#include <cstring>

namespace clients {

namespace {

constexpr const char* kTypes[] = {"",        "phone",  "tablet",  "laptop", "tv",   "speaker",
                                  "console", "camera", "printer", "watch",  "other"};
constexpr size_t kTypeCount = sizeof(kTypes) / sizeof(kTypes[0]);
static_assert(kTypeCount == static_cast<size_t>(DeviceType::kOther) + 1, "one name per type");

// Reads one character of valid UTF-8: its length, 0 if it is none.
size_t readUtf8(const uint8_t* s, size_t len, uint32_t& cp) {
  if (s[0] < 0x80) {
    cp = s[0];
    return 1;
  }
  const size_t n = s[0] >= 0xF0 ? 4 : s[0] >= 0xE0 ? 3 : 2;
  static constexpr uint32_t kLowest[] = {0, 0, 0x80, 0x800, 0x10000};
  if (s[0] < 0xC2 || s[0] > 0xF4 || n > len) return 0;
  cp = s[0] & (0x7Fu >> n);
  for (size_t i = 1; i < n; i++) {
    if ((s[i] & 0xC0) != 0x80) return 0;
    cp = (cp << 6) | (s[i] & 0x3Fu);
  }
  return cp < kLowest[n] || cp > 0x10FFFF || (cp >= 0xD800 && cp <= 0xDFFF) ? 0 : n;
}

int hexDigit(char c) {
  if (c >= '0' && c <= '9') return c - '0';
  if (c >= 'a' && c <= 'f') return c - 'a' + 10;
  if (c >= 'A' && c <= 'F') return c - 'A' + 10;
  return -1;
}

struct Range {
  uint32_t from, to;
};
template <size_t N>
bool within(const Range (&ranges)[N], uint32_t cp) {
  for (const Range& r : ranges)
    if (cp >= r.from && cp <= r.to) return true;
  return false;
}
// Zero width, or turns the writing direction around: with these, two names look the same or a name
// looks like another one.
constexpr Range kHidden[] = {{0x061C, 0x061C}, {0x200B, 0x200C}, {0x200E, 0x200F}, {0x202A, 0x202E},
                             {0x2060, 0x2060}, {0x2066, 0x2069}, {0xFEFF, 0xFEFF}};
// Fine next to others, but nothing to see on their own: spaces, joiners, fillers, variants.
constexpr Range kBlank[] = {{0x20, 0x20},     {0xA0, 0xA0},     {0xAD, 0xAD},     {0x034F, 0x034F},
                            {0x115F, 0x1160}, {0x1680, 0x1680}, {0x17B4, 0x17B5}, {0x180B, 0x180F},
                            {0x2000, 0x200A}, {0x200D, 0x200D}, {0x202F, 0x202F}, {0x205F, 0x205F},
                            {0x2061, 0x2065}, {0x206A, 0x206F}, {0x2800, 0x2800}, {0x3000, 0x3000},
                            {0x3164, 0x3164}, {0xFE00, 0xFE0F}, {0xFFA0, 0xFFA0}, {0xE0000, 0xE0FFF}};

bool readDeviceName(const char* text, size_t len, bool saved, char* out, size_t& outLen) {
  size_t chars = 0, used = 0, end = 0;  // end: without the spaces at the end
  bool visible = false;
  for (size_t i = 0, n; i < len; i += n) {
    uint32_t cp;
    n = readUtf8(reinterpret_cast<const uint8_t*>(text) + i, len - i, cp);
    if (!n || cp < 0x20 || (cp >= 0x7F && cp < 0xA0) || cp == 0x2028 || cp == 0x2029) return false;
    if (within(kHidden, cp)) {
      if (saved) continue;
      return false;
    }
    if (cp == ' ' && !used) continue;
    if (chars < kMaxNameChars) {
      memcpy(out + used, text + i, n);
      used += n;
    } else if (cp != ' ') {
      return false;
    }
    chars++;
    if (cp != ' ') end = used;
    visible |= !within(kBlank, cp);
  }
  if (end && !visible) {
    if (!saved) return false;
    end = 0;
  }
  out[end] = 0;
  outLen = end;
  return true;
}

}  // namespace

bool parseDeviceName(const char* text, size_t len, char* out, size_t& outLen) {
  return readDeviceName(text, len, false, out, outLen);
}

bool parseSavedDeviceName(const char* text, size_t len, char* out, size_t& outLen) {
  return readDeviceName(text, len, true, out, outLen);
}

const char* deviceTypeName(DeviceType t) {
  const size_t i = static_cast<size_t>(t);
  return i < kTypeCount ? kTypes[i] : "";
}

bool parseDeviceType(const char* text, size_t len, DeviceType& out) {
  for (size_t i = 0; i < kTypeCount; i++)
    if (strlen(kTypes[i]) == len && memcmp(kTypes[i], text, len) == 0) {
      out = static_cast<DeviceType>(i);
      return true;
    }
  return false;
}

void formatMac(const uint8_t* m, char (&out)[18]) {
  snprintf(out, sizeof(out), "%02x:%02x:%02x:%02x:%02x:%02x", m[0], m[1], m[2], m[3], m[4], m[5]);
}

bool parseMac(const char* text, size_t len, uint8_t (&out)[6]) {
  if (len != kMacText - 1) return false;
  uint8_t mac[6];
  uint8_t any = 0;
  for (size_t i = 0; i < 6; i++) {
    const int hi = hexDigit(text[3 * i]), lo = hexDigit(text[3 * i + 1]);
    if (hi < 0 || lo < 0 || (i < 5 && text[3 * i + 2] != ':')) return false;
    mac[i] = static_cast<uint8_t>(hi * 16 + lo);
    any |= mac[i];
  }
  if (!any || (mac[0] & 1)) return false;
  memcpy(out, mac, 6);
  return true;
}

void formatIp(uint32_t ip, char (&out)[16]) {
  uint8_t b[4];
  memcpy(b, &ip, 4);
  snprintf(out, sizeof(out), "%u.%u.%u.%u", b[0], b[1], b[2], b[3]);
}

bool parseIp(const char* s, size_t len, uint32_t& out) {
  uint8_t bytes[4];
  size_t i = 0;
  for (int part = 0; part < 4; part++) {
    unsigned v = 0;
    size_t digits = 0;
    while (i < len && s[i] >= '0' && s[i] <= '9') {
      v = v * 10 + static_cast<unsigned>(s[i++] - '0');
      if (++digits > 3 || v > 255) return false;
    }
    if (digits == 0) return false;
    bytes[part] = static_cast<uint8_t>(v);
    if (part == 3) break;
    if (i >= len || s[i] != '.') return false;
    i++;
  }
  if (i != len) return false;
  memcpy(&out, bytes, 4);
  return true;
}

}  // namespace clients
