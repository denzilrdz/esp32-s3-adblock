#pragma once
// The pairing key of two blockers (ARCHITECTURE.md §8.7): 128 random bits, made on the main
// board and typed in on the follower. It never travels between the two boards (while pairing it does between
// each and the browser): both sides derive one AES key per direction from it.

#include <cstddef>
#include <cstdint>

#include "hal/aead.h"
#include "hal/random.h"

namespace follow {

constexpr size_t kKeyBytes = 16;
constexpr size_t kKeyText = 28 + 6 + 1;  // "ABCD-EFGH-...": 7 groups of 4, with the NUL

struct PairingKey {
  uint8_t bytes[kKeyBytes] = {0};
};

// Only while the radio runs: before that esp_random() is not random enough.
PairingKey makeKey(hal::IRandom& random);
void randomBytes(hal::IRandom& random, uint8_t* out, size_t len);

// Crockford's base32 with 12 check bits, so that a typing mistake is noticed at once. Reading takes
// small letters, O for 0, I and L for 1, and ignores spaces and hyphens.
void formatKey(const PairingKey& key, char (&out)[kKeyText]);
bool parseKey(const char* text, size_t len, PairingKey& out);

struct DirectionKeys {
  uint8_t request[hal::IAead::kKey];  // follower to main board
  uint8_t reply[hal::IAead::kKey];
};
DirectionKeys deriveKeys(const PairingKey& key);

}  // namespace follow
