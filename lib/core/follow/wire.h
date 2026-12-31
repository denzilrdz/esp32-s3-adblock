#pragma once
// The two messages between a follower and its main board (ARCHITECTURE.md §8.6), sealed with
// AES-256-GCM. All numbers little-endian, all lengths fixed but for the settings file.
//
//   request  "ABF" 1 | nonce 12 | sealed: Request (120 bytes) | tag 16       as hex in a form field
//   reply    "ABF" 1 | nonce 12 | sealed: ReplyHead (80), settings file | tag 16
//
// The first four bytes are authenticated too, and for a reply also the challenge of the request
// that it answers: a reply that was recorded earlier, or made for another request, doesn't open.
// `token` and `counter` do the same for requests: the main board only does work for a request
// that carries its token of this start and a higher counter than the last one.

#include <cstddef>
#include <cstdint>

#include "config/backup.h"
#include "follow/key.h"
#include "hal/aead.h"
#include "hal/random.h"
#include "util/block.h"

namespace follow {

constexpr size_t kChallenge = 16, kToken = 16, kRevision = 32, kVersionText = 16, kHostText = 32;

struct Request {
  uint8_t challenge[kChallenge] = {0};
  uint8_t token[kToken] = {0};  // zero: not known yet
  uint64_t counter = 0;
  uint8_t revision[kRevision] = {0};  // what the follower has; zero: send everything
  char version[kVersionText] = {0};   // firmware, NUL-terminated
  char host[kHostText] = {0};
};

enum class Reply : uint8_t {
  kHello = 0,  // the token and counter to use: ask again
  kUnchanged = 1,
  kData = 2,
  kRefused = 3,  // with a Reason
};
enum class Reason : uint8_t {
  kNone = 0,
  kStorage = 1,     // the storage can't be read
  kIncomplete = 2,  // a list can't be read completely
  kReset = 3,       // the storage was started again since the key was made
  kMemory = 4,
  kLoop = 5,  // a permanent alias loops: such a file can't be imported
  kBusy = 6,  // asked too soon after the last copy
};

struct ReplyHead {
  static constexpr uint8_t kEmpty = 1;     // no rules, bans, names, rewrites or profiles
  static constexpr uint8_t kUploaded = 2;  // the main board uses an uploaded blocklist
  Reply reply = Reply::kHello;
  Reason reason = Reason::kNone;
  uint8_t flags = 0;
  uint32_t uptimeS = 0;
  uint8_t token[kToken] = {0};
  uint64_t counter = 0;  // the last one used
  uint8_t revision[kRevision] = {0};
  char version[kVersionText] = {0};
};

constexpr size_t kPrefix = 4 + hal::IAead::kNonce;
constexpr size_t kRequestBytes = kPrefix + 120 + hal::IAead::kTag;
constexpr size_t kRequestHex = 2 * kRequestBytes;
constexpr size_t kReplyHead = 80;
constexpr size_t kReplyOverhead = kPrefix + kReplyHead + hal::IAead::kTag;
constexpr size_t kMaxReply = kReplyOverhead + config::kMaxBackupBytes;

// `hex` gets kRequestHex characters and a NUL.
bool sealRequest(hal::IAead& aead, const DirectionKeys& keys, hal::IRandom& random, const Request& r,
                 char (&hex)[kRequestHex + 1]);
// A request in a later version of this format, which nobody here can read.
bool otherFormat(const char* hex, size_t len);
// False: damaged, or another key.
bool openRequest(hal::IAead& aead, const DirectionKeys& keys, const char* hex, size_t len, Request& out);

// A reply is made where the settings file is written: beginReply() leaves room at the front of
// the empty `out`, the text follows, sealReply() fills in the rest. False: no memory.
bool beginReply(util::TextBlock& out, size_t textBytes);
bool sealReply(hal::IAead& aead, const DirectionKeys& keys, hal::IRandom& random,
               const uint8_t (&challenge)[kChallenge], const ReplyHead& head, util::TextBlock& out);
// Decrypts `data` where it is. `text`: the settings file in it, only with Reply::kData.
bool openReply(hal::IAead& aead, const DirectionKeys& keys, const uint8_t (&challenge)[kChallenge],
               char* data, size_t len, ReplyHead& head, const char*& text, size_t& textLen);

}  // namespace follow
