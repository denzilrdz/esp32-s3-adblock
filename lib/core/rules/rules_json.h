#pragma once
// The custom rules as JSON, {"block":["ads.example.com"],"allow":[],"allowUntil":[]}, made
// piece by piece while it is sent. As one text next to full lists it needed another 0.5 MB of PSRAM,
// and without that the dashboard could not show the rules, nor remove any.

#include <cstddef>
#include <utility>

#include "rules/rule_list.h"
#include "rules/timed_allow.h"

namespace rules {

class RulesJson {
 public:
  // Neither may be null. Rules in normal form never need escaping (rule_domain.h).
  // `timed`: {"d": name, "s": seconds left, "wait": until the clock is synced}.
  RulesJson(RuleListPtr block, RuleListPtr allow, util::Block<TimedAllowView> timed)
      : lists_{std::move(block), std::move(allow)}, timed_(std::move(timed)) {}

  size_t size();                       // of the whole text; before the first read()
  size_t read(char* out, size_t cap);  // the next bytes; 0 at the end

 private:
  size_t writeTimed(size_t i);  // into item_

  RuleListPtr lists_[2];
  util::Block<TimedAllowView> timed_;
  char item_[kMaxRuleDomain + 48];
  const char* pending_ = "{\"block\":[";
  size_t list_ = 0;  // 2: timed_, 3: past all
  size_t at_ = 0;    // in the list's text, or the entry
  bool inRule_ = false;
};

}  // namespace rules
