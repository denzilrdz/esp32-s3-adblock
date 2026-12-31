#pragma once
// The project's public keys (signing/*.pub.pem, built in by tools/embed_signing_keys.py) and the ECDSA check
// of a firmware upload (update/signature.h).

#include "hal/signature_verifier.h"
#include "update/signature.h"

namespace platform {

// Both nullptr in a build without keys.
const update::SigningKeys& signingKeys();

// Needs a few KB of internal RAM while it runs. Without them it says kFailed, so nothing is installed.
class EcdsaVerifier final : public hal::ISignatureVerifier {
 public:
  hal::Verdict verify(const uint8_t* key, const uint8_t* digest, const uint8_t* sig, size_t sigLen) override;
};

}  // namespace platform
