#pragma once
// Compact JSON assembled directly into a growable buffer. The buffer must expose
// length(), reserve(n) and concat(data, len), returning false on allocation failure.
// Unlike chained String additions, this needs no intermediate strings per field.

#include <cmath>
#include <cstdio>
#include <cstring>
#include <type_traits>

namespace util {

struct JsonQuoted {
  const char* data;
  size_t len;
};

template <typename Buffer>
class CompactJson {
 public:
  explicit CompactJson(Buffer& out, size_t initial) : out_(out), capacity_(initial) {
    ok_ = out_.reserve(initial);
  }

  bool ok() const { return ok_; }

  CompactJson& operator<<(const char* s) {
    append(s, strlen(s));
    return *this;
  }

  template <typename T, typename = std::enable_if_t<std::is_integral_v<T>>>
  CompactJson& operator<<(T n) {
    char buf[32];
    int len;
    if constexpr (std::is_signed_v<T>)
      len = snprintf(buf, sizeof(buf), "%lld", static_cast<long long>(n));
    else
      len = snprintf(buf, sizeof(buf), "%llu", static_cast<unsigned long long>(n));
    formatted(buf, len, sizeof(buf));
    return *this;
  }

  // Temperature is the only decimal field, displayed to one decimal place.
  CompactJson& operator<<(double n) {
    if (!std::isfinite(n)) return *this << "null";
    char buf[32];
    formatted(buf, snprintf(buf, sizeof(buf), "%.1f", n), sizeof(buf));
    return *this;
  }

  CompactJson& operator<<(JsonQuoted q) {
    *this << "\"";
    size_t start = 0;
    for (size_t i = 0; i < q.len && ok_; i++) {
      const auto c = static_cast<unsigned char>(q.data[i]);
      const char* escape = nullptr;
      char control[7];
      switch (c) {
        case '"': escape = "\\\""; break;
        case '\\': escape = "\\\\"; break;
        case '\n': escape = "\\n"; break;
        case '\r': escape = "\\r"; break;
        case '\t': escape = "\\t"; break;
        default:
          if (c < 0x20) {
            snprintf(control, sizeof(control), "\\u%04x", static_cast<unsigned>(c));
            escape = control;
          }
      }
      if (!escape) continue;
      append(q.data + start, i - start);
      *this << escape;
      start = i + 1;
    }
    append(q.data + start, q.len - start);
    return *this << "\"";
  }

 private:
  void formatted(const char* buf, int len, size_t cap) {
    if (len < 0 || static_cast<size_t>(len) >= cap)
      ok_ = false;
    else
      append(buf, static_cast<size_t>(len));
  }

  void append(const char* data, size_t len) {
    if (!ok_ || !len) return;
    const size_t need = out_.length() + len;
    if (need > capacity_) {
      const size_t grown = capacity_ + capacity_ / 2;
      capacity_ = need > grown ? need : grown;
      if (!out_.reserve(capacity_)) {
        capacity_ = need;
        if (!out_.reserve(capacity_)) {
          ok_ = false;
          return;
        }
      }
    }
    ok_ = out_.concat(data, len);
  }

  Buffer& out_;
  size_t capacity_;
  bool ok_;
};

}  // namespace util
