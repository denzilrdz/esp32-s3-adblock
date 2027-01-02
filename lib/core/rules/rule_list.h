#pragma once
// One custom rule list (/custom.txt, /allow.txt) in memory: a single block of text, exactly
// what the file holds, one rule per line. A thousand rules as a thousand strings used up
// the internal RAM, and the next boot hung before Wi-Fi started (2026-12).
//
// A list that is in use never changes. An edit makes a new one, which is saved and then
// takes the old one's place, so a failed save leaves nothing to undo, and readers keep a
// RuleListPtr instead of a copy.

#include <cstddef>
#include <cstdint>
#include <memory>

#include "rules/rule_domain.h"
#include "util/block.h"

namespace rules {

// kNotLoaded: the file can't be read, so an edit would lose what else is in it.
// kTimedNotLoaded: the same for the allow rules with an end (timed_allow.h), whose file no
// settings import replaces.
enum class RuleStatus {
  kOk,
  kInvalidDomain,
  kListFull,
  kPatternsFull,
  kNotFound,
  kNotSaved,
  kNotLoaded,
  kTimedNotLoaded,
  kNoMemory
};

// A domain or a pattern in normal form (rule_domain.h). Not NUL-terminated.
struct Rule {
  const char* text;
  size_t len;
};

class RuleList {
 public:
  explicit RuleList(util::Memory memory) : text_(memory) {}

  const char* text() const { return text_.data(); }  // each rule followed by '\n'
  size_t bytes() const { return text_.size(); }
  size_t count() const { return count_; }
  size_t patterns() const { return patterns_; }  // of these, those with "*"
  // Whether there is room for one more like `r`: domains and patterns have a limit each.
  RuleStatus room(Rule r, size_t maxDomains) const;
  bool contains(Rule r) const;
  util::Memory memory() const { return text_.memory(); }

  // For building a list. False: no memory, nothing added.
  bool reserve(size_t bytes) { return text_.reserve(bytes); }
  bool add(Rule r);
  bool addAll(const RuleList& other);
  void trim() { text_.trim(); }

  class Iterator {
   public:
    Iterator(const char* at, const char* end);
    Rule operator*() const { return {at_, len_}; }
    Iterator& operator++();
    bool operator!=(const Iterator& o) const { return at_ != o.at_; }

   private:
    void measure();
    const char* at_;
    const char* end_;
    size_t len_ = 0;
  };
  Iterator begin() const { return {text(), text() + bytes()}; }
  Iterator end() const { return {text() + bytes(), text() + bytes()}; }

 private:
  util::TextBlock text_;
  size_t count_ = 0;
  size_t patterns_ = 0;
};

using RuleListPtr = std::shared_ptr<const RuleList>;

// The list after an edit, in the same kind of memory. `next` stays null if nothing changes
// (kOk: the rule is already there) or on an error.
RuleStatus withRule(const RuleList& list, Rule r, size_t maxDomains, RuleListPtr& next);
RuleStatus withoutRule(const RuleList& list, Rule r, RuleListPtr& next);

// Whether an allow rule for `name` (normal form) goes over one of these block rules: one for the
// name itself, above it or below it, or a pattern that matches it or has its fixed end below it
// (other patterns can match something below it too). `name` can also be a pattern: then one that
// matches a block rule. `which`: the first, valid as long as the list.
bool goesOver(const RuleList& blocks, const char* name, Rule& which);
// For the rule that goesOver() found: is it for the name itself, and not only for something below it?
bool blocksItself(Rule r, const char* name);

// Fills an empty list without duplicates (settings import). A hash table finds them: going
// through the text for each new rule read ~127 MB for a full list of long names.
class UniqueRules {
 public:
  enum class Added { kAdded, kDuplicate, kFull, kNoMemory };

  UniqueRules(RuleList& list, size_t maxRules);
  Added add(Rule r);

 private:
  RuleList& list_;
  size_t max_;
  util::Block<uint32_t> slots_;  // where a rule starts in the text, plus 1; 0 = free
  size_t mask_ = 0;
};

// Reads the file's text, in pieces of any size, into a list. Lines that are no valid
// rule are dropped, and so is what exceeds `maxDomains` or kMaxPatterns.
class RuleReader {
 public:
  RuleReader(RuleList& list, size_t maxDomains) : list_(list), max_(maxDomains) {}

  // False: out of memory, the list lacks rules.
  bool add(const char* p, size_t n);
  // The text is complete: takes a last line without a newline. Leave it out after a failed
  // load, that line may be cut short.
  bool finish() { return endLine(); }

 private:
  bool endLine();

  RuleList& list_;
  size_t max_;
  char line_[kMaxRuleDomain + 67];  // some room for spaces, "*." and a CR
  size_t len_ = 0;
  bool tooLong_ = false;
};

}  // namespace rules
