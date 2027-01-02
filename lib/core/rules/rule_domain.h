#pragma once
// Custom block/allow rule domains: one normal form for the dashboard, the rule files
// and settings imports. Trims spaces, lower-cases, drops leading "*." / "." and
// trailing dots; then needs 3..253 characters of [a-z0-9-_.] with an inner dot and no
// empty label.

//
// A rule can also be a pattern with "*" (blocklist/pattern_set.h): the same characters, at most
// 100, at least two of them letters or digits. "*.example.com" is no pattern but the domain.

#include <cstddef>
#include <cstring>

namespace rules {

constexpr size_t kMaxRuleDomain = 253;
constexpr size_t kMaxPatterns = 32;  // per list: each query is compared with all of them

// Writes the normal form to out (NUL-terminated, cap >= kMaxRuleDomain + 1).
bool normaliseRuleDomain(const char* in, size_t len, char* out, size_t cap);
// A domain or a pattern, each in its only normal form.
bool normaliseRule(const char* in, size_t len, char* out, size_t cap);
inline bool isPattern(const char* rule, size_t len) {  // one in normal form
  return memchr(rule, '*', len) != nullptr;
}
// The same for a name that is asked for: also "localhost", without a dot.
bool normaliseName(const char* in, size_t len, char* out, size_t cap);

}  // namespace rules
