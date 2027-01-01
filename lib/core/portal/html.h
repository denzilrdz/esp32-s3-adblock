#pragma once
// Writes HTML piece by piece, so that a setup page never has to exist as one block in
// internal RAM (scarce while the access point and the station both run). Every text that
// isn't ours goes through text(): network names are whatever a neighbour's router sends.

#include <cstddef>
#include <cstdint>
#include <string_view>

namespace portal {

class Html {
 public:
  virtual ~Html() = default;

  // Trusted markup.
  Html& raw(std::string_view markup) {
    write(markup.data(), markup.size());
    return *this;
  }
  Html& number(unsigned value);
  // Untrusted text, safe between tags and in quoted attributes. Bytes that aren't UTF-8,
  // control characters and marks that turn the reading direction become U+FFFD.
  Html& text(std::string_view untrusted);
  // The exact bytes as lowercase hex: how a form sends a name back that isn't valid text.
  Html& hex(std::string_view bytes);

 protected:
  virtual void write(const char* data, size_t len) = 0;
};

// Measures a page before it is sent, for its Content-Length.
class HtmlCounter final : public Html {
 public:
  size_t size() const { return size_; }

 protected:
  void write(const char*, size_t len) override { size_ += len; }

 private:
  size_t size_ = 0;
};

// Collects a page in `buffer` and passes each full buffer to send(data, len). Once send()
// returns false (client gone, time is up) the rest of the page is dropped.
template <typename Send>
class HtmlPieces final : public Html {
 public:
  HtmlPieces(char* buffer, size_t size, Send send) : buffer_(buffer), size_(size), send_(send) {}

  // Sends what is left. False if the page didn't go out completely.
  bool finish() {
    flush();
    return ok_;
  }

 protected:
  void write(const char* data, size_t len) override {
    for (size_t i = 0; i < len && ok_; i++) {
      buffer_[used_++] = data[i];
      if (used_ == size_) flush();
    }
  }

 private:
  void flush() {
    if (ok_ && used_) ok_ = send_(static_cast<const char*>(buffer_), used_);
    used_ = 0;
  }

  char* buffer_;
  size_t size_;
  Send send_;
  size_t used_ = 0;
  bool ok_ = true;
};

// Whether a person would see anything of this text: not if it is only spaces and marks
// without a width.
bool hasVisible(std::string_view s);

// Reads what Html::hex() wrote into `out` (NUL-terminated). False for anything else, an
// empty name, one that doesn't fit, or one with a zero byte.
bool parseHex(std::string_view hex, char* out, size_t outSize);

}  // namespace portal
