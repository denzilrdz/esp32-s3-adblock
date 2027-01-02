#include "rules/rule_list.h"

#include <cstring>

#include "blocklist/hash.h"
#include "blocklist/pattern_set.h"

namespace rules {

namespace {

bool same(Rule a, Rule b) {
  return a.len == b.len && memcmp(a.text, b.text, a.len) == 0;
}

// The rule in the list's own text, or null.
const char* find(const RuleList& list, Rule r) {
  for (const Rule have : list)
    if (same(have, r)) return have.text;
  return nullptr;
}

}  // namespace

bool RuleList::contains(Rule r) const {
  return find(*this, r) != nullptr;
}

bool RuleList::add(Rule r) {
  const size_t before = text_.size();
  if (text_.append(r.text, r.len) && text_.push('\n')) {
    count_++;
    patterns_ += isPattern(r.text, r.len);
    return true;
  }
  text_.truncate(before);
  return false;
}

bool RuleList::addAll(const RuleList& other) {
  if (!text_.append(other.text(), other.bytes())) return false;
  count_ += other.count_;
  patterns_ += other.patterns_;
  return true;
}

RuleStatus RuleList::room(Rule r, size_t maxDomains) const {
  if (isPattern(r.text, r.len)) return patterns_ < kMaxPatterns ? RuleStatus::kOk : RuleStatus::kPatternsFull;
  return count_ - patterns_ < maxDomains ? RuleStatus::kOk : RuleStatus::kListFull;
}

RuleList::Iterator::Iterator(const char* at, const char* end) : at_(at), end_(end) {
  measure();
}

RuleList::Iterator& RuleList::Iterator::operator++() {
  at_ += len_ + 1;
  measure();
  return *this;
}

void RuleList::Iterator::measure() {
  if (at_ == end_) return;
  const void* nl = memchr(at_, '\n', static_cast<size_t>(end_ - at_));
  len_ = static_cast<size_t>(static_cast<const char*>(nl) - at_);  // each rule ends with one
}

RuleStatus withRule(const RuleList& list, Rule r, size_t maxDomains, RuleListPtr& next) {
  next = nullptr;
  if (find(list, r)) return RuleStatus::kOk;
  const RuleStatus room = list.room(r, maxDomains);
  if (room != RuleStatus::kOk) return room;
  auto made = std::make_shared<RuleList>(list.memory());
  if (!made->reserve(list.bytes() + r.len + 1) || !made->addAll(list) || !made->add(r))
    return RuleStatus::kNoMemory;
  next = std::move(made);
  return RuleStatus::kOk;
}

RuleStatus withoutRule(const RuleList& list, Rule r, RuleListPtr& next) {
  next = nullptr;
  const char* at = find(list, r);
  if (!at) return RuleStatus::kNotFound;
  auto made = std::make_shared<RuleList>(list.memory());
  if (!made->reserve(list.bytes() - r.len - 1)) return RuleStatus::kNoMemory;
  for (const Rule have : list)
    if (have.text != at && !made->add(have)) return RuleStatus::kNoMemory;
  next = std::move(made);
  return RuleStatus::kOk;
}

bool goesOver(const RuleList& blocks, const char* name, Rule& which) {
  const size_t len = strlen(name);
  // `parent` is the end of `longer`, after a dot, or all of it.
  const auto under = [](Rule longer, Rule parent) {
    const size_t n = longer.len, m = parent.len;
    return n >= m && !memcmp(longer.text + n - m, parent.text, m) &&
           (n == m || longer.text[n - m - 1] == '.');
  };
  const Rule own{name, len};
  const blocklist::Pattern pattern(name, len);  // matches nothing if it is a domain
  for (const Rule r : blocks) {
    bool over = under(r, own);  // also a pattern that ends below the name: no "*" in the name
    if (isPattern(r.text, r.len))
      over = over || blocklist::Pattern(r.text, r.len).matches(name, len);
    else
      over = over || under(own, r) || pattern.matches(r.text, r.len);
    if (!over) continue;
    which = r;
    return true;
  }
  return false;
}

bool blocksItself(Rule r, const char* name) {
  const size_t len = strlen(name);
  return isPattern(r.text, r.len) ? blocklist::Pattern(r.text, r.len).matches(name, len) : r.len <= len;
}

UniqueRules::UniqueRules(RuleList& list, size_t maxRules)
    : list_(list), max_(maxRules), slots_(list.memory()) {
  size_t n = 16;
  while (n < 2 * maxRules) n *= 2;  // at most half full
  if (!slots_.reserve(n)) return;
  while (slots_.size() < n) slots_.push(0);
  mask_ = n - 1;
}

UniqueRules::Added UniqueRules::add(Rule r) {
  if (!mask_) return Added::kNoMemory;
  size_t i = static_cast<size_t>(blocklist::hashDomain(r.text, r.len)) & mask_;
  for (; slots_[i]; i = (i + 1) & mask_) {
    const size_t at = slots_[i] - 1;
    // A rule holds no newline, so this also compares the length.
    if (list_.bytes() - at > r.len && list_.text()[at + r.len] == '\n' &&
        memcmp(list_.text() + at, r.text, r.len) == 0)
      return Added::kDuplicate;
  }
  if (list_.count() >= max_) return Added::kFull;
  const size_t at = list_.bytes();
  if (!list_.add(r)) return Added::kNoMemory;
  slots_.data()[i] = static_cast<uint32_t>(at + 1);
  return Added::kAdded;
}

bool RuleReader::add(const char* p, size_t n) {
  for (size_t i = 0; i < n; i++) {
    if (p[i] == '\n') {
      if (!endLine()) return false;
    } else if (len_ < sizeof(line_)) {
      line_[len_++] = p[i];
    } else {
      tooLong_ = true;
    }
  }
  return true;
}

bool RuleReader::endLine() {
  char d[kMaxRuleDomain + 1];
  bool ok = true;
  if (!tooLong_ && normaliseRule(line_, len_, d, sizeof(d))) {
    const Rule r{d, strlen(d)};
    if (list_.room(r, max_) == RuleStatus::kOk) ok = list_.add(r);
  }
  len_ = 0;
  tooLong_ = false;
  return ok;
}

}  // namespace rules
