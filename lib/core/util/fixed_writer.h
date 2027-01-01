#pragma once
// snprintf into a fixed buffer; remembers an overflow instead of cutting the text short.

#include <cstdarg>
#include <cstddef>
#include <cstdio>

namespace util {

class FixedWriter {
 public:
  FixedWriter(char* out, size_t cap) : out_(out), cap_(cap) {
    if (cap_) out_[0] = 0;
  }
  void add(const char* fmt, ...) __attribute__((format(printf, 2, 3))) {
    if (failed_) return;
    va_list ap;
    va_start(ap, fmt);
    const int n = vsnprintf(out_ + len_, cap_ - len_, fmt, ap);
    va_end(ap);
    if (n < 0 || static_cast<size_t>(n) >= cap_ - len_) {
      failed_ = true;
      return;
    }
    len_ += static_cast<size_t>(n);
  }
  size_t finish() const { return failed_ ? 0 : len_; }  // the length, 0 = it didn't fit

 private:
  char* out_;
  size_t cap_;
  size_t len_ = 0;
  bool failed_ = false;
};

}  // namespace util
