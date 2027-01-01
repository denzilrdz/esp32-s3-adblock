#include "follow/wire.h"

#include <cstring>

#include "util/bytes.h"

namespace follow {

namespace {

constexpr uint8_t kMagic[4] = {'A', 'B', 'F', 1};  // the last one is the version of the format

int hexDigit(char c) {
  if (c >= '0' && c <= '9') return c - '0';
  if (c >= 'a' && c <= 'f') return c - 'a' + 10;
  return -1;
}

// Version and host name are shown on the dashboard: nothing but plain characters.
template <size_t N>
void takeText(char (&out)[N], const uint8_t* in) {
  memset(out, 0, N);
  for (size_t i = 0; i + 1 < N && in[i]; i++)
    out[i] = in[i] > 0x20 && in[i] < 0x7f ? static_cast<char>(in[i]) : '?';
}

template <size_t N>
void putText(uint8_t* out, const char (&in)[N]) {
  memcpy(out, in, N);
  out[N - 1] = 0;
}

void replyAad(const uint8_t (&challenge)[kChallenge], uint8_t (&aad)[4 + kChallenge]) {
  memcpy(aad, kMagic, 4);
  memcpy(aad + 4, challenge, kChallenge);
}

}  // namespace

bool sealRequest(hal::IAead& aead, const DirectionKeys& keys, hal::IRandom& random, const Request& r,
                 char (&hex)[kRequestHex + 1]) {
  uint8_t m[kRequestBytes];
  memcpy(m, kMagic, 4);
  randomBytes(random, m + 4, hal::IAead::kNonce);
  uint8_t* const p = m + kPrefix;
  memcpy(p, r.challenge, kChallenge);
  memcpy(p + 16, r.token, kToken);
  util::writeU64Le(p + 32, r.counter);
  memcpy(p + 40, r.revision, kRevision);
  putText(p + 72, r.version);
  putText(p + 88, r.host);
  constexpr size_t kPlain = kRequestBytes - kPrefix - hal::IAead::kTag;
  static_assert(88 + kHostText == kPlain);
  if (!aead.seal(keys.request, m + 4, m, 4, p, kPlain, p + kPlain)) return false;
  for (size_t i = 0; i < kRequestBytes; i++) {
    hex[2 * i] = "0123456789abcdef"[m[i] >> 4];
    hex[2 * i + 1] = "0123456789abcdef"[m[i] & 15];
  }
  hex[kRequestHex] = 0;
  return true;
}

bool otherFormat(const char* hex, size_t len) {
  return len >= 8 && memcmp(hex, "414246", 6) == 0 && memcmp(hex + 6, "01", 2) != 0;
}

bool openRequest(hal::IAead& aead, const DirectionKeys& keys, const char* hex, size_t len, Request& out) {
  if (len != kRequestHex) return false;
  uint8_t m[kRequestBytes];
  for (size_t i = 0; i < kRequestBytes; i++) {
    const int hi = hexDigit(hex[2 * i]), lo = hexDigit(hex[2 * i + 1]);
    if (hi < 0 || lo < 0) return false;
    m[i] = static_cast<uint8_t>(hi << 4 | lo);
  }
  if (memcmp(m, kMagic, 4) != 0) return false;
  uint8_t* const p = m + kPrefix;
  constexpr size_t kPlain = kRequestBytes - kPrefix - hal::IAead::kTag;
  if (!aead.open(keys.request, m + 4, m, 4, p, kPlain, p + kPlain)) return false;
  memcpy(out.challenge, p, kChallenge);
  memcpy(out.token, p + 16, kToken);
  out.counter = util::readU64Le(p + 32);
  memcpy(out.revision, p + 40, kRevision);
  takeText(out.version, p + 72);
  takeText(out.host, p + 88);
  return true;
}

bool beginReply(util::TextBlock& out, size_t textBytes) {
  static constexpr char kRoom[kPrefix + kReplyHead] = {0};
  return out.reserve(kReplyOverhead + textBytes) && out.append(kRoom, sizeof(kRoom));
}

bool sealReply(hal::IAead& aead, const DirectionKeys& keys, hal::IRandom& random,
               const uint8_t (&challenge)[kChallenge], const ReplyHead& head, util::TextBlock& out) {
  static constexpr char kNoTag[hal::IAead::kTag] = {0};
  if (!out.ok() || out.size() < kPrefix + kReplyHead) return false;
  const size_t sealed = out.size() - kPrefix;
  if (!out.append(kNoTag, sizeof(kNoTag))) return false;
  auto* const m = reinterpret_cast<uint8_t*>(out.data());
  memcpy(m, kMagic, 4);
  randomBytes(random, m + 4, hal::IAead::kNonce);
  uint8_t* const p = m + kPrefix;
  p[0] = static_cast<uint8_t>(head.reply);
  p[1] = static_cast<uint8_t>(head.reason);
  p[2] = head.flags;
  p[3] = 0;
  util::writeU32Le(p + 4, head.uptimeS);
  memcpy(p + 8, head.token, kToken);
  util::writeU64Le(p + 24, head.counter);
  memcpy(p + 32, head.revision, kRevision);
  putText(p + 64, head.version);
  static_assert(64 + kVersionText == kReplyHead);
  uint8_t aad[4 + kChallenge];
  replyAad(challenge, aad);
  return aead.seal(keys.reply, m + 4, aad, sizeof(aad), p, sealed, p + sealed);
}

bool openReply(hal::IAead& aead, const DirectionKeys& keys, const uint8_t (&challenge)[kChallenge],
               char* data, size_t len, ReplyHead& head, const char*& text, size_t& textLen) {
  if (len < kReplyOverhead || len > kMaxReply || memcmp(data, kMagic, 4) != 0) return false;
  auto* const m = reinterpret_cast<uint8_t*>(data);
  uint8_t* const p = m + kPrefix;
  const size_t sealed = len - kPrefix - hal::IAead::kTag;
  uint8_t aad[4 + kChallenge];
  replyAad(challenge, aad);
  if (!aead.open(keys.reply, m + 4, aad, sizeof(aad), p, sealed, p + sealed)) return false;
  // It comes from the main board. What a later version may add is still checked.
  if (p[0] > static_cast<uint8_t>(Reply::kRefused)) return false;
  head.reply = static_cast<Reply>(p[0]);
  head.reason = static_cast<Reason>(p[1]);
  head.flags = p[2];
  head.uptimeS = util::readU32Le(p + 4);
  memcpy(head.token, p + 8, kToken);
  head.counter = util::readU64Le(p + 24);
  memcpy(head.revision, p + 32, kRevision);
  takeText(head.version, p + 64);
  text = data + kPrefix + kReplyHead;
  textLen = sealed - kReplyHead;
  return head.reply == Reply::kData ? textLen > 0 : textLen == 0;
}

}  // namespace follow
