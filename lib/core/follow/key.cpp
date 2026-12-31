#include "follow/key.h"

#include <cstring>

#include "util/sha256.h"

namespace follow {

namespace {

constexpr char kDigits[] = "0123456789ABCDEFGHJKMNPQRSTVWXYZ";
constexpr size_t kSymbols = 28;                     // 140 bits: the key and 12 check bits
constexpr size_t kPacked = (kSymbols * 5 + 7) / 8;  // 18 bytes, the last 4 bits are 0

void pack(const PairingKey& key, uint8_t (&out)[kPacked]) {
  uint8_t digest[util::kSha256Size];
  util::sha256(key.bytes, kKeyBytes, digest);
  memcpy(out, key.bytes, kKeyBytes);
  out[kKeyBytes] = digest[0];
  out[kKeyBytes + 1] = digest[1] & 0xf0;
}

int digitOf(char c) {
  if (c >= 'a' && c <= 'z') c = static_cast<char>(c - 'a' + 'A');
  if (c == 'O') c = '0';
  if (c == 'I' || c == 'L') c = '1';
  const char* at = c ? strchr(kDigits, c) : nullptr;
  return at ? static_cast<int>(at - kDigits) : -1;
}

}  // namespace

void randomBytes(hal::IRandom& random, uint8_t* out, size_t len) {
  for (size_t i = 0; i < len; i += 4) {
    const uint32_t r = random.next32();
    memcpy(out + i, &r, len - i < 4 ? len - i : 4);
  }
}

PairingKey makeKey(hal::IRandom& random) {
  PairingKey key;
  randomBytes(random, key.bytes, kKeyBytes);
  return key;
}

void formatKey(const PairingKey& key, char (&out)[kKeyText]) {
  uint8_t packed[kPacked];
  pack(key, packed);
  size_t n = 0;
  for (size_t i = 0; i < kSymbols; i++) {
    if (i && i % 4 == 0) out[n++] = '-';
    unsigned v = 0;
    for (size_t bit = i * 5; bit < i * 5 + 5; bit++) v = v << 1 | ((packed[bit / 8] >> (7 - bit % 8)) & 1u);
    out[n++] = kDigits[v];
  }
  out[n] = 0;
}

bool parseKey(const char* text, size_t len, PairingKey& out) {
  uint8_t packed[kPacked] = {0}, expected[kPacked];
  size_t symbols = 0;
  for (size_t i = 0; i < len; i++) {
    if (text[i] == '-' || text[i] == ' ' || text[i] == '\t' || text[i] == '\r' || text[i] == '\n') continue;
    const int v = digitOf(text[i]);
    if (v < 0 || symbols == kSymbols) return false;
    for (size_t b = 0; b < 5; b++) {
      const size_t bit = symbols * 5 + b;
      if (v >> (4 - b) & 1) packed[bit / 8] |= static_cast<uint8_t>(0x80 >> (bit % 8));
    }
    symbols++;
  }
  if (symbols != kSymbols) return false;
  PairingKey key;
  memcpy(key.bytes, packed, kKeyBytes);
  pack(key, expected);
  if (memcmp(expected, packed, kPacked) != 0) return false;
  out = key;
  return true;
}

DirectionKeys deriveKeys(const PairingKey& key) {
  static constexpr char kRequest[] = "esp32-s3-adblock follow v1 request";
  static constexpr char kReply[] = "esp32-s3-adblock follow v1 reply";
  DirectionKeys out;
  util::hmacSha256(key.bytes, kKeyBytes, reinterpret_cast<const uint8_t*>(kRequest), sizeof(kRequest) - 1,
                   out.request);
  util::hmacSha256(key.bytes, kKeyBytes, reinterpret_cast<const uint8_t*>(kReply), sizeof(kReply) - 1,
                   out.reply);
  return out;
}

}  // namespace follow
