#include "rules/rules_json.h"

#include <cstdio>
#include <cstring>

namespace rules {

size_t RulesJson::writeTimed(size_t i) {
  const TimedAllowView& v = timed_[i];
  return static_cast<size_t>(snprintf(item_, sizeof(item_), "%s{\"d\":\"%s\",\"s\":%lu,\"wait\":%s}",
                                      i ? "," : "", v.domain, static_cast<unsigned long>(v.secondsLeft),
                                      v.pending ? "true" : "false"));
}

size_t RulesJson::size() {
  size_t n = strlen("{\"block\":[],\"allow\":[],\"allowUntil\":[]}");
  for (size_t i = 0; i < timed_.size(); i++) n += writeTimed(i);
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
    if (list_ == 3) break;
    if (list_ == 2) {
      if (at_ < timed_.size()) {
        writeTimed(at_++);
        pending_ = item_;
      } else {
        pending_ = "]}";
        list_++;
      }
      continue;
    }
    const RuleList& l = *lists_[list_];
    if (at_ == l.bytes()) {
      pending_ = list_ == 0 ? "],\"allow\":[" : "],\"allowUntil\":[";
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
