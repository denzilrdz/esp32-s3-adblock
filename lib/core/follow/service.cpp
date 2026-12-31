#include "follow/service.h"

#include <strings.h>

#include <cstring>

#include "config/static_ip.h"

namespace follow {

namespace {

constexpr Said kNoStorage = {507, "the storage can't be read; nothing changed"};
constexpr Said kNotSaved = {507, "not saved: the settings storage is full or damaged; nothing changed"};

}  // namespace

Said Service::makeKey(IBoard& board, char (&key)[kKeyText]) {
  if (follower_.on() || follower_.connecting())
    return {409, "this blocker follows another one, so none can follow it; stop following first"};
  if (!board.storageOk()) return kNoStorage;
  if (!source_.makeKey(key)) return kNotSaved;
  return {200, ""};
}

Said Service::removeKey() {
  if (!source_.hasKey()) return {200, "there is no key"};
  if (!source_.removeKey()) return kNotSaved;
  return {200, "key withdrawn; no blocker can follow this one any more"};
}

Said Service::start(IBoard& board, const char* address, const char* key, uint32_t ownIp,
                    const char* hostname) {
  if (source_.hasKey())
    return {409,
            "this blocker has a key for others to follow it, so it can't follow one itself; "
            "withdraw the key first"};
  if (follower_.on()) return {409, "this blocker follows another one already; stop following first"};
  char to[kMaxAddress + 1];
  if (!parseAddress(address, strlen(address), to))
    return {400,
            "enter the IP address of the main blocker (like 192.168.1.5) or its name (like "
            "s3adblock.local)"};
  uint32_t ip = 0;
  const size_t host = strlen(hostname);
  const bool sameName = strncasecmp(to, hostname, host) == 0 && strcmp(to + host, ".local") == 0;
  if (sameName || (config::parseIpv4(to, ip) && ip == ownIp))
    return {400, "that is the address of this blocker; enter the one of the main blocker"};
  PairingKey k;
  if (!parseKey(key, strlen(key), k))
    return {400,
            "that is not a key of a main blocker; check it for a typing mistake (28 letters and digits)"};
  if (!board.storageOk()) return kNoStorage;
  follower_.start(to, k);
  return {200, "asking the main blocker"};
}

Said Service::stop() {
  if (!follower_.on() && !follower_.connecting()) return {200, "this blocker follows no other"};
  if (!follower_.stop()) return kNotSaved;
  return {200, "stopped; everything that was copied stays and can be changed here"};
}

Said Service::now(bool takeEmpty) {
  if (!follower_.on() && !follower_.connecting()) return {409, "this blocker follows no other"};
  follower_.askNow(takeEmpty);
  return {200, "asking the main blocker"};
}

Said Service::pull(uint32_t clientIp, const char* hex, size_t len, IBoard& board, util::TextBlock& out) {
  const int code = source_.answer(clientIp, hex, len, board, out);
  switch (code) {
    case 200: return {200, ""};
    case 426: return {426, "another version of the format"};
    case 429: return {429, "too many wrong keys; try again later"};
    case 507: return {507, "not enough free memory"};
    default: return {403, "wrong key"};
  }
}

}  // namespace follow
