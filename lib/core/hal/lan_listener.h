#pragma once
// Listens to what devices at home send to everybody, and asks them who they are.

#include <cstddef>
#include <cstdint>

namespace hal {

class ILanListener {
 public:
  virtual ~ILanListener() = default;
  // Neither waits. Called again and again: what can't be done now is done then.
  virtual void listen(bool on) = 0;
  // Sends one mDNS question to everybody, or nothing if it can't now.
  virtual void ask(const uint8_t* msg, size_t len) = 0;
};

}  // namespace hal
