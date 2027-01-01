#pragma once
// The hardware address behind an IPv4 address of the local network, as the network stack knows it.

#include <cstdint>

namespace hal {

class IArpTable {
 public:
  virtual ~IArpTable() = default;
  // `ip` in network byte order. False if it isn't known now. Called from the DNS tasks: never
  // sends anything, never allocates, returns within a fraction of a millisecond.
  virtual bool macOf(uint32_t ip, uint8_t (&mac)[6]) = 0;
};

}  // namespace hal
