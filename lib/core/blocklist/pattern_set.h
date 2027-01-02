#pragma once
// Custom rules with "*" (ARCHITECTURE.md §6.1): "*" stands for any characters, dots too, or none.
// Like every other rule a pattern also covers what is below it: one that starts with a character
// may begin at the start of any label. Its end is the end of the name.
//
// Every query goes through them, and who sends queries chooses the names. So each part between
// two stars is found with its table of borders (Knuth-Morris-Pratt): the work for a pattern
// grows with the length of the name alone. Trying each place again took over 25 ms for 64 patterns.

#include <cstddef>
#include <cstdint>

#include "util/block.h"

namespace blocklist {

constexpr size_t kMaxPatternText = 100;

// A pattern in normal form (rules::normaliseRule), ready for lookups.
class Pattern {
 public:
  Pattern(const char* text, size_t len);  // longer than kMaxPatternText: matches nothing
  bool matches(const char* name, size_t len) const;
  const char* text() const { return text_; }
  size_t size() const { return len_; }

 private:
  size_t find(size_t part, size_t partLen, const char* name, size_t from, size_t len, bool atLabel) const;

  uint8_t len_ = 0, first_ = 0, last_ = 0;  // first_, last_: where the first and the last star are
  char text_[kMaxPatternText];
  uint8_t border_[kMaxPatternText];
};

class PatternSet {
 public:
  PatternSet() = default;  // stays empty
  explicit PatternSet(util::Memory memory) : patterns_(memory) {}
  bool reserve(size_t patterns) { return patterns_.reserve(patterns); }
  void add(const char* text, size_t len) { patterns_.push(Pattern(text, len)); }
  size_t size() const { return patterns_.size(); }
  // The first that matches, or null. `skip`: the text of one that doesn't count, or null.
  const Pattern* match(const char* name, size_t len, const char* skip = nullptr) const;

 private:
  util::Block<Pattern> patterns_;
};

}  // namespace blocklist
