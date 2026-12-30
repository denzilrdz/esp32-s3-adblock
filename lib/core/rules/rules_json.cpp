#include "rules/rules_json.h"

#include <cstring>

namespace rules {

size_t RulesJson::size() const {
  size_t n = strlen("{\"block\":[],\"allow\":[]}");
  for (const RuleListPtr& l : lists_) {
    // A rule's newline makes room for one quote; the other quote and the commas come on top.
    n += l->bytes() + l->count();
    if (l->count()) n += l->count() - 1;
  }
  return n;
}

size_t RulesJson::read(char* out, size_t cap) {
  size_t n = 0;
  while (n < cap) {
    if (*pending_) {
      out[n++] = *pending_++;
      continue;
    }
    if (list_ == 2) break;
    const RuleList& l = *lists_[list_];
    if (at_ == l.bytes()) {
      pending_ = list_ == 0 ? "],\"allow\":[" : "]}";
      list_++;
      at_ = 0;
    } else if (!inRule_) {
      pending_ = at_ ? ",\"" : "\"";
      inRule_ = true;
    } else {
      const char c = l.text()[at_++];
      if (c == '\n') inRule_ = false;
      out[n++] = c == '\n' ? '"' : c;
    }
  }
  return n;
}

}  // namespace rules
