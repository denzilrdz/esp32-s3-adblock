#pragma once
// Edits of one custom rule list (/custom.txt, /allow.txt: one domain per line). An edit is
// planned and written out before the list in memory changes: a failed save leaves nothing
// to undo. Templates, so that the device's String and std::string (tests) both work.

#include <cstddef>
#include <cstring>
#include <vector>

namespace rules {

// kNotLoaded: the file can't be read, so an edit would lose what else is in it.
enum class RuleStatus { kOk, kInvalidDomain, kListFull, kNotFound, kNotSaved, kNotLoaded };

constexpr size_t kNoRule = static_cast<size_t>(-1);

// What an edit does to the list: leave out entry `skip`, append `add`. Neither: nothing
// to save.
template <typename Str>
struct RuleEdit {
  RuleStatus status = RuleStatus::kOk;
  size_t skip = kNoRule;
  const Str* add = nullptr;
  bool changes() const { return skip != kNoRule || add != nullptr; }
};

template <typename Str>
size_t findRule(const std::vector<Str>& list, const Str& domain) {
  for (size_t i = 0; i < list.size(); i++)
    if (list[i] == domain) return i;
  return kNoRule;
}

// `domain` is in normal form (rule_domain.h) and must outlive the edit.
template <typename Str>
RuleEdit<Str> planAdd(const std::vector<Str>& list, const Str& domain, size_t maxRules) {
  RuleEdit<Str> e;
  if (findRule(list, domain) != kNoRule) return e;  // already there
  if (list.size() >= maxRules)
    e.status = RuleStatus::kListFull;
  else
    e.add = &domain;
  return e;
}

template <typename Str>
RuleEdit<Str> planRemove(const std::vector<Str>& list, const Str& domain) {
  RuleEdit<Str> e;
  e.skip = findRule(list, domain);
  if (e.skip == kNoRule) e.status = RuleStatus::kNotFound;
  return e;
}

// Size of the file for the edited list.
template <typename Str>
size_t ruleTextSize(const std::vector<Str>& list, const RuleEdit<Str>& e) {
  size_t n = e.add ? e.add->length() + 1 : 0;
  for (size_t i = 0; i < list.size(); i++)
    if (i != e.skip) n += list[i].length() + 1;
  return n;
}

// Writes the file's text; `out` holds ruleTextSize() bytes.
template <typename Str>
void writeRuleText(const std::vector<Str>& list, const RuleEdit<Str>& e, char* out) {
  const auto line = [&out](const Str& d) {
    memcpy(out, d.c_str(), d.length());
    out += d.length();
    *out++ = '\n';
  };
  for (size_t i = 0; i < list.size(); i++)
    if (i != e.skip) line(list[i]);
  if (e.add) line(*e.add);
}

template <typename Str>
void applyEdit(std::vector<Str>& list, const RuleEdit<Str>& e) {
  if (e.skip != kNoRule) list.erase(list.begin() + static_cast<std::ptrdiff_t>(e.skip));
  if (e.add) list.push_back(*e.add);
}

}  // namespace rules
