#include "blocklist/pattern_set.h"

#include <cstring>

namespace blocklist {

Pattern::Pattern(const char* text, size_t len) {
  const void* star = len <= kMaxPatternText ? memchr(text, '*', len) : nullptr;
  if (!star) return;
  len_ = static_cast<uint8_t>(len);
  memcpy(text_, text, len);
  first_ = static_cast<uint8_t>(static_cast<const char*>(star) - text);
  size_t part = 0;  // borders count within one part between stars
  for (size_t i = 0; i < len; i++) {
    border_[i] = 0;
    if (text_[i] == '*') {
      last_ = static_cast<uint8_t>(i);
      part = i + 1;
    } else if (i > part) {
      size_t k = border_[i - 1];
      while (k && text_[i] != text_[part + k]) k = border_[part + k - 1];
      if (text_[i] == text_[part + k]) k++;
      border_[i] = static_cast<uint8_t>(k);
    }
  }
}

// Where the part is in the name, at `from` or later; `len` if nowhere.
size_t Pattern::find(size_t part, size_t partLen, const char* name, size_t from, size_t len,
                     bool atLabel) const {
  const char* const want = text_ + part;
  size_t k = 0;
  for (size_t i = from; i < len; i++) {
    while (k && name[i] != want[k]) k = border_[part + k - 1];
    if (name[i] == want[k]) k++;
    if (k < partLen) continue;
    const size_t at = i + 1 - partLen;
    if (!atLabel || at == 0 || name[at - 1] == '.') return at;
    k = border_[part + k - 1];
  }
  return len;
}

bool Pattern::matches(const char* name, size_t len) const {
  if (!len_) return false;
  const size_t tail = len_ - last_ - size_t{1};
  if (tail > len || memcmp(name + len - tail, text_ + last_ + 1, tail) != 0) return false;
  const size_t end = len - tail;  // the other parts are before it
  size_t at = 0;
  if (first_) {
    at = find(0, first_, name, 0, end, true);
    if (at == end) return false;
    at += first_;
  }
  // The earliest place is always the best one: it leaves the most for what follows.
  for (size_t part = first_ + size_t{1}; part <= last_;) {
    size_t n = 0;
    while (text_[part + n] != '*') n++;
    at = find(part, n, name, at, end, false);
    if (at == end) return false;
    at += n;
    part += n + 1;
  }
  return true;
}

const Pattern* PatternSet::match(const char* name, size_t len, const char* skip) const {
  for (size_t i = 0; i < patterns_.size(); i++) {
    const Pattern& p = patterns_[i];
    if (!p.matches(name, len)) continue;
    if (skip && strlen(skip) == p.size() && memcmp(skip, p.text(), p.size()) == 0) continue;
    return &p;
  }
  return nullptr;
}

}  // namespace blocklist
