#include "update/list_origin.h"

#include <cstdio>
#include <cstdlib>
#include <cstring>

namespace update {

namespace {

constexpr size_t kCrcChars = 8;  // then a space and the URL

}  // namespace

void ListOrigin::begin() {
  char value[kCrcChars + 1 + sizeof(url_)];
  crc_ = 0;
  url_[0] = 0;
  if (!kv_.getString(kKey, value, sizeof(value)) || strlen(value) <= kCrcChars + 1) return;
  char* end = nullptr;
  const uint32_t crc = static_cast<uint32_t>(strtoul(value, &end, 16));
  if (end != value + kCrcChars || *end != ' ') return;
  crc_ = crc;
  snprintf(url_, sizeof(url_), "%s", end + 1);
}

bool ListOrigin::downloaded(const char* url) {
  if (saved_ && crc_ == liveCrc_ && !strcmp(url_, url)) return true;
  const size_t len = strlen(url);
  if (len >= sizeof(url_)) {
    uploaded();  // can't be set (config::validBlocklistUrl): unknown rather than wrong
    return false;
  }
  crc_ = liveCrc_;
  memcpy(url_, url, len + 1);
  char value[kCrcChars + 1 + sizeof(url_)];
  snprintf(value, sizeof(value), "%08lX %s", static_cast<unsigned long>(crc_), url_);
  saved_ = kv_.setString(kKey, value);
  return saved_;
}

bool ListOrigin::uploaded() {
  if (saved_ && !url_[0]) return true;
  crc_ = 0;
  url_[0] = 0;
  char left[kCrcChars + 1 + sizeof(url_)];
  // erase() can't tell "failed" from "wasn't there".
  saved_ = kv_.erase(kKey) || !kv_.getString(kKey, left, sizeof(left));
  return saved_;
}

}  // namespace update
