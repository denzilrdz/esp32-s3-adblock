#pragma once
// One short TCP connection to another device of this network. Every call returns within about a
// second and may feed the watchdog; the total time is up to the caller (follow/exchange.h).

#include <cstddef>
#include <cstdint>

namespace hal {

class ILink {
 public:
  static constexpr int kClosed = 0, kError = -1, kNothingYet = -2;

  virtual ~ILink() = default;
  // The IPv4 address (host byte order) of a name that ends in .local. May take two seconds.
  virtual bool resolve(const char* name, uint32_t& ip) = 0;
  virtual bool open(uint32_t ip) = 0;                   // port 80; host byte order
  virtual int write(const char* data, size_t len) = 0;  // bytes taken, or one of the above
  virtual int read(char* data, size_t cap) = 0;         // the same
  virtual void close() = 0;                             // harmless when repeated
};

}  // namespace hal
