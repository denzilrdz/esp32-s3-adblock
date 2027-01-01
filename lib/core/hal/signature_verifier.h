#pragma once

#include <cstddef>
#include <cstdint>

namespace hal {

enum class Verdict : uint8_t {
  kValid,
  kWrong,   // made with another key, or for something else, or damaged
  kFailed,  // couldn't be checked, for instance out of memory: says nothing about the signature
};

// Checks an ECDSA P-256 signature (mbedTLS on the device).
class ISignatureVerifier {
 public:
  virtual ~ISignatureVerifier() = default;
  // key: a public key as an uncompressed point (0x04, X, Y: 65 bytes). digest: 32 bytes, SHA-256 of the
  // message. sig: DER.
  virtual Verdict verify(const uint8_t* key, const uint8_t* digest, const uint8_t* sig, size_t sigLen) = 0;
};

}  // namespace hal
