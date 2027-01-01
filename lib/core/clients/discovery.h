#pragma once
// What devices say about themselves, read from what they send anyway: the DHCP request of a device
// that joins the Wi-Fi, and its answer to an mDNS question. Every byte is hostile, and all of it is
// only a claim: any device at home can send it in the name of another one. It is for showing only
// (ARCHITECTURE.md §5.9).
//
// Nothing here allocates. A name is what the device sent, or nothing; a type may be a guess.

#include <cstddef>
#include <cstdint>

#include "clients/device_text.h"

namespace clients {

// How sure a type is. A better one replaces a weaker one, never the other way round.
enum class TypeFrom : uint8_t {
  kNothing,
  kSmart,    // looks like an embedded device
  kClass,    // Android, by its DHCP program: most often a phone
  kMusic,    // plays music from Spotify: a speaker, but also a TV or a computer
  kWord,     // a word in its name, or the DHCP program of a computer
  kService,  // what it offers, or its model
};

struct Hint {
  uint8_t mac[6] = {0};  // DHCP only
  uint8_t nameRank = 0;  // of its source, 0 = no name; each source has its own
  uint8_t nameLen = 0;
  TypeFrom typeFrom = TypeFrom::kNothing;
  DeviceType type = DeviceType::kNone;
  char name[kMaxNameBytes + 1] = {0};
};

constexpr uint8_t kDhcpNameRank = 1;

// A name as it may be shown: the rules of parseSavedDeviceName(), cut to kMaxNameChars characters.
// False for words that name no device ("localhost", "SpotifyConnect", "android-1a2b3c4d"). `host`: a host
// name from DHCP, so "Acme-Nova-5" becomes "Acme Nova 5". The usual domains of home networks go (".local").
bool cleanFoundName(const char* text, size_t len, bool host, char (&out)[kMaxNameBytes + 1], size_t& outLen);

// The better one of what `out` has and what the words of a text say. `from`: how sure a word in it is.
// Only the first kMaxGuessBytes are searched: what comes later tells no more, and it is work for each row.
constexpr size_t kMaxGuessBytes = 64;
void guessByWords(const char* text, size_t len, TypeFrom from, Hint& out);
void guessByDhcpClass(const char* text, size_t len, Hint& out);  // option 60

// Quick looks in lwIP's thread, before a packet takes a place in the queue.
bool mayBeDhcpRequest(const uint8_t* pkt, size_t len);
bool mayBeMdnsReply(const uint8_t* pkt, size_t len, uint16_t id);

// A DISCOVER, REQUEST or INFORM of a client (without the UDP header). False: it isn't one, or any
// option in it is cut off or there twice.
bool parseDhcpRequest(const uint8_t* pkt, size_t len, Hint& out);

// mDNS: one question per service, and what the answers are good for.
size_t mdnsServiceCount();
// "Who offers this?", for a port of our own: the answers come to that port, not to everybody (RFC 6762
// §6.7). Returns the length, 0 if it doesn't fit.
size_t buildMdnsQuestion(size_t service, uint16_t id, uint8_t* out, size_t cap);
constexpr size_t kMdnsQuestionBytes = 64;  // enough for all of them
// The answer that came from `from` (network byte order). False: it doesn't fit the question, speaks for
// another address (a sleep proxy), or says nothing.
bool parseMdnsReply(const uint8_t* pkt, size_t len, size_t service, uint16_t id, uint32_t from, Hint& out);

#ifdef ADBLOCK_COUNT_STEPS
// Tests and fuzzing: the rounds of all loops over what a packet says, about one per byte looked at. A packet
// that takes far more than others would hold loop() up until the watchdog restarts the board.
extern uint64_t discoverySteps;
constexpr uint64_t kMaxDiscoverySteps = 500000;  // by the limits in the code no packet gets there
#endif

}  // namespace clients
