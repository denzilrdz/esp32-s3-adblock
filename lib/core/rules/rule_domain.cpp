#include "rules/rule_domain.h"

#include <cstring>

#include "blocklist/pattern_set.h"

namespace rules {

bool normaliseName(const char* in, size_t len, char* out, size_t cap) {
  if (!in || !out || cap <= kMaxRuleDomain) return false;
  auto space = [](char c) { return c == ' ' || c == '\t' || c == '\r' || c == '\n'; };
  while (len && space(*in)) in++, len--;
  while (len && space(in[len - 1])) len--;
  while (len) {
    if (len >= 2 && in[0] == '*' && in[1] == '.')
      in += 2, len -= 2;
    else if (in[0] == '.')
      in++, len--;
    else
      break;
  }
  while (len && in[len - 1] == '.') len--;
  if (len == 0 || len > kMaxRuleDomain) return false;
  for (size_t i = 0; i < len; i++) {
    char c = in[i];
    if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
    if (!((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '-' || c == '.' || c == '_')) return false;
    if (c == '.' && i + 1 < len && in[i + 1] == '.') return false;
    out[i] = c;
  }
  out[len] = 0;
  return true;
}

bool normaliseRuleDomain(const char* in, size_t len, char* out, size_t cap) {
  return normaliseName(in, len, out, cap) && strlen(out) >= 3 && strchr(out, '.');
}

bool normaliseRule(const char* in, size_t len, char* out, size_t cap) {
  if (normaliseRuleDomain(in, len, out, cap)) return true;
  if (!in || !out || cap <= kMaxRuleDomain) return false;
  const auto space = [](char c) { return c == ' ' || c == '\t' || c == '\r' || c == '\n'; };
  while (len && space(*in)) in++, len--;
  while (len && space(in[len - 1])) len--;
  while (len && in[len - 1] == '.') len--;
  size_t n = 0, solid = 0;  // solid: letters and digits
  for (size_t i = 0; i < len; i++) {
    char c = in[i];
    if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
    const bool alnum = (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9');
    if (!alnum && c != '-' && c != '.' && c != '_' && c != '*') return false;
    if (n && c == out[n - 1] && c == '.') return false;
    if (n && c == out[n - 1] && c == '*') continue;
    if (!n && c == '.') continue;
    if (n == kMaxRuleDomain) return false;
    solid += alnum;
    out[n++] = c;
  }
  // "*.ads*.com": what is below a rule is covered anyway.
  size_t skip = 0;
  while (n - skip > 2 && out[skip] == '*' && out[skip + 1] == '.' && isPattern(out + skip + 2, n - skip - 2))
    skip += 2;
  memmove(out, out + skip, n - skip);
  n -= skip;
  out[n] = 0;
  // "**.example.com"
  if (n > 2 && out[0] == '*' && out[1] == '.' && !isPattern(out + 1, n - 1) && strchr(out + 2, '.')) {
    memmove(out, out + 2, n - 1);
    return true;
  }
  return isPattern(out, n) && solid >= 2 && n <= blocklist::kMaxPatternText;
}

}  // namespace rules
