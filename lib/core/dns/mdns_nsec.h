#pragma once
// mDNS (<hostname>.local): says "this name has no IPv6 address" in our own replies.
//
// The board has only an IPv4 address, and the mDNS component answers a question for an IPv6
// one with the IPv4 address alone. macOS then waits 5 s for the rest before it hands out the
// name. RFC 6762 §6.1 and §6.2 want an NSEC record there, listing the types that do exist.
// Remove this once the component does it itself: see src/platform/mdns_nsec.cpp.

#include <cstddef>
#include <cstdint>

namespace dns {

constexpr size_t kMdnsNsecBytes = 17;  // the record, with a compressed name

// Appends the record to the mDNS packet pkt[0..len) with room for `cap` bytes, if it is a
// reply with the address (A) of <host>.local, and returns the new length. Otherwise nothing
// changes and `len` comes back: a question or probe, a goodbye (TTL 0), any IPv6 address or
// NSEC of that name, only other names, no room, or anything that can't be read to its end.
size_t appendMdnsNsec(uint8_t* pkt, size_t len, size_t cap, const char* host);

}  // namespace dns
