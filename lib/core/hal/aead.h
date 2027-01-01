#pragma once
// AES-256-GCM. On the device mbedTLS (src/platform/aes_gcm.h), on the host a small software
// version (tools/sim_board/soft_gcm.h); test_follow checks that one against published vectors.

#include <cstddef>
#include <cstdint>

namespace hal {

class IAead {
 public:
  static constexpr size_t kKey = 32, kNonce = 12, kTag = 16;
  virtual ~IAead() = default;

  // Encrypts `data` where it is. A nonce must never be used twice with one key.
  virtual bool seal(const uint8_t* key, const uint8_t* nonce, const uint8_t* aad, size_t aadLen,
                    uint8_t* data, size_t len, uint8_t* tag) = 0;
  // Decrypts `data` where it is. False: not what was sealed with this key, nonce and `aad`, and
  // nothing of `data` is left to be used by mistake (all zero).
  virtual bool open(const uint8_t* key, const uint8_t* nonce, const uint8_t* aad, size_t aadLen,
                    uint8_t* data, size_t len, const uint8_t* tag) = 0;
};

}  // namespace hal
