#include "portal/html.h"

#include <cstdio>

namespace portal {

namespace {

constexpr std::string_view kReplacement = "\xEF\xBF\xBD";  // U+FFFD

// Length of the UTF-8 sequence at the start of `s` and its code point, or 0 if it is not
// valid (overlong, surrogate, too large, cut off).
size_t decode(std::string_view s, uint32_t& code) {
  const auto at = [&s](size_t i) { return static_cast<uint8_t>(s[i]); };
  const uint8_t first = at(0);
  if (first < 0x80) {
    code = first;
    return 1;
  }
  const size_t len = first >= 0xF0 ? 4 : first >= 0xE0 ? 3 : 2;
  if (first < 0xC2 || first > 0xF4 || s.size() < len) return 0;
  code = first & (0x7F >> len);
  for (size_t i = 1; i < len; i++) {
    if ((at(i) & 0xC0) != 0x80) return 0;
    code = code << 6 | (at(i) & 0x3F);
  }
  if ((len == 3 && code < 0x800) || (len == 4 && code < 0x10000)) return 0;
  if ((code >= 0xD800 && code <= 0xDFFF) || code > 0x10FFFF) return 0;
  return len;
}

bool unprintable(uint32_t c) {
  return c < 0x20 || (c >= 0x7F && c < 0xA0) ||  // control characters
         c == 0x061C || c == 0x200E || c == 0x200F || (c >= 0x2028 && c <= 0x202E) ||
         (c >= 0x2066 && c <= 0x2069);  // line separators, direction marks
}

bool blank(uint32_t c) {
  return c == ' ' || c == 0xA0 || c == 0xAD || c == 0x034F || c == 0x115F || c == 0x1160 || c == 0x1680 ||
         c == 0x180E || (c >= 0x2000 && c <= 0x200D) || c == 0x202F || (c >= 0x205F && c <= 0x2064) ||
         c == 0x2800 || c == 0x3000 || c == 0x3164 || (c >= 0xFE00 && c <= 0xFE0F) || c == 0xFEFF ||
         c == 0xFFA0 || (c >= 0xE0000 && c <= 0xE0FFF);
}

int hexValue(char c) {
  if (c >= '0' && c <= '9') return c - '0';
  if (c >= 'a' && c <= 'f') return c - 'a' + 10;
  return -1;
}

}  // namespace

Html& Html::number(unsigned value) {
  char digits[12];
  const int n = snprintf(digits, sizeof(digits), "%u", value);
  return raw({digits, static_cast<size_t>(n)});
}

Html& Html::text(std::string_view s) {
  while (!s.empty()) {
    uint32_t code = 0;
    const size_t len = decode(s, code);
    if (len == 0 || unprintable(code)) {
      raw(kReplacement);
    } else {
      switch (code) {
        case '&': raw("&amp;"); break;
        case '<': raw("&lt;"); break;
        case '>': raw("&gt;"); break;
        case '"': raw("&#34;"); break;
        case '\'': raw("&#39;"); break;
        default: raw(s.substr(0, len));
      }
    }
    s.remove_prefix(len ? len : 1);
  }
  return *this;
}

Html& Html::hex(std::string_view bytes) {
  static const char kDigits[] = "0123456789abcdef";
  for (const char c : bytes) {
    const auto b = static_cast<uint8_t>(c);
    const char pair[2] = {kDigits[b >> 4], kDigits[b & 15]};
    raw({pair, sizeof(pair)});
  }
  return *this;
}

bool hasVisible(std::string_view s) {
  while (!s.empty()) {
    uint32_t code = 0;
    const size_t len = decode(s, code);
    if (len == 0 || !blank(code)) return true;  // what isn't text is shown as U+FFFD
    s.remove_prefix(len);
  }
  return false;
}

bool parseHex(std::string_view hex, char* out, size_t outSize) {
  const size_t n = hex.size() / 2;
  if (hex.size() % 2 != 0 || n == 0 || n >= outSize) return false;
  for (size_t i = 0; i < n; i++) {
    const int high = hexValue(hex[2 * i]), low = hexValue(hex[2 * i + 1]);
    if (high < 0 || low < 0 || (high == 0 && low == 0)) return false;
    out[i] = static_cast<char>(high << 4 | low);
  }
  out[n] = 0;
  return true;
}

}  // namespace portal
