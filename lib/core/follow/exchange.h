#pragma once
// One HTTP request of a follower to its main board: POST /api/follow/pull on port 80, no
// redirects. Nothing here can be trusted, whoever answers: what counts is sealed (wire.h).

#include <cstddef>
#include <cstdint>

#include "hal/clock.h"
#include "hal/link.h"
#include "util/block.h"

namespace follow {

constexpr const char* kPullPath = "/api/follow/pull";
constexpr size_t kMaxAddress = 63;

enum class Exchange : uint8_t {
  kOk,          // an answer came, whatever its status
  kNoName,      // nobody has this .local name
  kNotPrivate,  // the name leads to an address outside of home networks: nothing was sent
  kSelf,        // it leads to this board
  kNoAnswer,    // not reachable
  kBroken,      // cut off, too long, too slow or not HTTP
  kNoMemory,
};

struct Answer {
  int http = 0;
  util::TextBlock body;  // only of a 200
};

// An address as somebody types it: "192.168.1.5", "s3adblock.local", "s3adblock", with http:// or a
// "/" at the end if they like. `out` gets the IPv4 address or the name with .local. False: neither, or
// not an address of a home network.
bool parseAddress(const char* text, size_t len, char (&out)[kMaxAddress + 1]);
// Private or link-local, not the board itself (127.x). Host byte order.
bool homeAddress(uint32_t ip);

// Status and Content-Length of a complete HTTP/1.x head. False: neither can be read, or the body has no
// plain length.
bool parseHead(const char* head, size_t len, int& status, size_t& contentLength);

// Begins no step after `untilMs` (IClock::monotonicMs()), however slowly the other side sends; one step of
// `link` takes up to 2 s. `ownIp`: host byte order.
Exchange exchange(hal::ILink& link, const hal::IClock& clock, uint64_t untilMs, const char* address,
                  uint32_t ownIp, const char* body, size_t bodyLen, util::Memory memory, Answer& out);

}  // namespace follow
