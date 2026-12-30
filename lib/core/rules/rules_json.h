#pragma once
// Both custom rule lists as JSON, {"block":["ads.example.com"],"allow":[]}, made piece by
// piece while it is sent. As one text next to full lists it needed another 0.5 MB of PSRAM,
// and without that the dashboard could not show the rules, nor remove any.

#include <cstddef>
#include <utility>

#include "rules/rule_list.h"

namespace rules {

class RulesJson {
 public:
  // Neither may be null. Rules in normal form never need escaping (rule_domain.h).
  RulesJson(RuleListPtr block, RuleListPtr allow) : lists_{std::move(block), std::move(allow)} {}

  size_t size() const;                 // of the whole text
  size_t read(char* out, size_t cap);  // the next bytes; 0 at the end

 private:
  RuleListPtr lists_[2];
  const char* pending_ = "{\"block\":[";
  size_t list_ = 0;  // 2: past both
  size_t at_ = 0;    // in the list's text
  bool inRule_ = false;
};

}  // namespace rules
