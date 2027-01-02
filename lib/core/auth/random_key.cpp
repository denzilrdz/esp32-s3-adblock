#include "auth/random_key.h"

#include <cstdio>
#include <cstring>

#include "util/bytes.h"

namespace auth {

namespace {

void hashOf(const char* key, uint8_t (&out)[util::kSha256Size]) {
  util::sha256(reinterpret_cast<const uint8_t*>(key), RandomKey::kLength, out);
}

}  // namespace

RandomKey::RandomKey(hal::IKeyValueStore& kv, const hal::IClock& clock, const char* storeKey,
                     const char* prefix)
    : kv_(kv), clock_(clock), wrong_(clock), storeKey_(storeKey), prefix_(prefix) {
  size_t len = 0;
  exists_ = kv_.getBlob(storeKey_, hash_, sizeof(hash_), len) && len == sizeof(hash_);
}

bool RandomKey::make(hal::IRandom& random, char (&out)[kLength + 1]) {
  char key[kLength + 1];
  snprintf(key, sizeof(key), "%s", prefix_);
  for (size_t at = 3; at < kLength; at += 8)
    snprintf(key + at, 9, "%08lx", static_cast<unsigned long>(random.next32()));
  uint8_t h[util::kSha256Size];
  hashOf(key, h);
  if (!kv_.setBlob(storeKey_, h, sizeof(h))) return false;
  memcpy(hash_, h, sizeof(h));
  exists_ = true;
  used_ = false;
  memcpy(out, key, sizeof(key));
  return true;
}

bool RandomKey::remove() {
  if (!eraseStored(kv_, storeKey_)) return false;
  exists_ = used_ = false;
  return true;
}

bool RandomKey::verify(const char* key) {
  if (!exists_ || !key || strlen(key) != kLength) return false;
  uint8_t h[util::kSha256Size];
  hashOf(key, h);
  if (!util::constantTimeEqual(h, hash_, sizeof(h))) return false;
  used_ = true;
  usedMs_ = clock_.monotonicMs();
  return true;
}

KeyCheck RandomKey::check(const char* given, uint32_t client, uint32_t& retryAfterS) {
  retryAfterS = 0;
  if (verify(given)) {
    wrong_.onSuccess(client);
    return KeyCheck::kOpen;
  }
  if (!wrong_.allowed(client)) {
    retryAfterS = wrong_.retryAfterSeconds(client);
    return KeyCheck::kLocked;
  }
  wrong_.onFailure(client);
  return KeyCheck::kWrong;
}

int32_t RandomKey::usedSecondsAgo() const {
  if (!used_) return -1;
  const uint64_t s = (clock_.monotonicMs() - usedMs_) / 1000;
  return s > INT32_MAX ? INT32_MAX : static_cast<int32_t>(s);
}

bool RandomKey::eraseStored(hal::IKeyValueStore& kv, const char* storeKey) {
  uint8_t old[util::kSha256Size];
  size_t len = 0;
  if (!kv.getBlob(storeKey, old, sizeof(old), len)) return true;
  // Overwritten first, as in PasswordStore::eraseStored(): only a write proves that the flash follows.
  const uint8_t none = 0;
  if (!kv.setBlob(storeKey, &none, sizeof(none))) return false;
  kv.erase(storeKey);
  return true;
}

const char* bearerKey(const char* header) {
  static const char kScheme[] = "bearer ";
  if (!header) return nullptr;
  for (size_t i = 0; kScheme[i]; i++) {
    const char c = header[i];
    if ((c >= 'A' && c <= 'Z' ? static_cast<char>(c + 32) : c) != kScheme[i]) return nullptr;
  }
  header += sizeof(kScheme) - 1;
  while (*header == ' ') header++;
  return header;
}

}  // namespace auth
