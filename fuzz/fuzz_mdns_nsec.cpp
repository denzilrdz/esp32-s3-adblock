// libFuzzer target: a packet of the mDNS component through appendMdnsNsec(). It either stays
// as it was, or grows by exactly one record, and a second pass finds nothing left to add.

#include <cstddef>
#include <cstdint>
#include <cstring>

#include "dns/mdns_nsec.h"

extern "C" int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size) {
  static uint8_t pkt[2048];
  if (size == 0) return 0;
  const size_t room = data[0] % 40;  // around the 17 bytes of the record
  data++;
  size--;
  if (size == 0 || size + room > sizeof(pkt)) return 0;
  memcpy(pkt, data, size);
  const size_t n = dns::appendMdnsNsec(pkt, size, size + room, "s3adblock");
  if (n == size) {
    if (memcmp(pkt, data, size) != 0) __builtin_trap();
    return 0;
  }
  if (n != size + dns::kMdnsNsecBytes || n > size + room) __builtin_trap();
  if (memcmp(pkt, data, 10) != 0 || memcmp(pkt + 12, data + 12, size - 12) != 0) __builtin_trap();
  if (dns::appendMdnsNsec(pkt, n, sizeof(pkt), "s3adblock") != n) __builtin_trap();
  return 0;
}
