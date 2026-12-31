#include "rules/rule_list.h"

#include <cstring>

#include "blocklist/hash.h"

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
    return true;
  }
  text_.truncate(before);
  return false;
}

bool RuleList::addLines(const char* lines, size_t bytes, size_t count) {
  if (!text_.append(lines, bytes)) return false;
  count_ += count;
  return true;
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

RuleStatus withRule(const RuleList& list, Rule r, size_t maxRules, RuleListPtr& next) {
  next = nullptr;
  if (find(list, r)) return RuleStatus::kOk;
  if (list.count() >= maxRules) return RuleStatus::kListFull;
  auto made = std::make_shared<RuleList>(list.memory());
  if (!made->reserve(list.bytes() + r.len + 1) || !made->addLines(list.text(), list.bytes(), list.count()) ||
      !made->add(r))
    return RuleStatus::kNoMemory;
  next = std::move(made);
  return RuleStatus::kOk;
}

RuleStatus withoutRule(const RuleList& list, Rule r, RuleListPtr& next) {
  next = nullptr;
  const char* at = find(list, r);
  if (!at) return RuleStatus::kNotFound;
  const size_t before = static_cast<size_t>(at - list.text());
  const size_t after = before + r.len + 1;
  auto made = std::make_shared<RuleList>(list.memory());
  if (!made->reserve(list.bytes() - r.len - 1) || !made->addLines(list.text(), before, 0) ||
      !made->addLines(list.text() + after, list.bytes() - after, list.count() - 1))
    return RuleStatus::kNoMemory;
  next = std::move(made);
  return RuleStatus::kOk;
}

bool goesOver(const RuleList& blocks, const char* name, Rule& which) {
  const size_t len = strlen(name);
  // One is the other, or a parent of it: the end of the longer one, after a dot.
  const auto under = [](const char* longer, size_t n, const char* parent, size_t m) {
    return !memcmp(longer + n - m, parent, m) && (n == m || longer[n - m - 1] == '.');
  };
  for (const Rule r : blocks) {
    if (r.len > len ? !under(r.text, r.len, name, len) : !under(name, len, r.text, r.len)) continue;
    which = r;
    return true;
  }
  return false;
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
  if (!tooLong_ && list_.count() < max_ && normaliseRuleDomain(line_, len_, d, sizeof(d)))
    ok = list_.add({d, strlen(d)});
  len_ = 0;
  tooLong_ = false;
  return ok;
}

}  // namespace rules
