#include "platform/signature_check.h"

#include <mbedtls/asn1.h>
#include <mbedtls/ecdsa.h>
#include <mbedtls/ecp.h>

#include "signing_keys.h"  // generated from signing/ (tools/embed_signing_keys.py)

namespace platform {

namespace {

struct Ecdsa {
  Ecdsa() {
    mbedtls_ecp_group_init(&group);
    mbedtls_ecp_point_init(&point);
    mbedtls_ecdsa_init(&ctx);
  }
  ~Ecdsa() {
    mbedtls_ecdsa_free(&ctx);
    mbedtls_ecp_point_free(&point);
    mbedtls_ecp_group_free(&group);
  }
  mbedtls_ecp_group group;
  mbedtls_ecp_point point;
  mbedtls_ecdsa_context ctx;
};

// Does this error say something about the signature? Any other one is about this device.
bool wrongSignature(int err) {
  switch (err) {
    case MBEDTLS_ERR_ECP_VERIFY_FAILED:
    case MBEDTLS_ERR_ECP_SIG_LEN_MISMATCH:
    // Not DER: mbedtls_ecdsa_read_signature() adds the two codes.
    case MBEDTLS_ERR_ECP_BAD_INPUT_DATA + MBEDTLS_ERR_ASN1_OUT_OF_DATA:
    case MBEDTLS_ERR_ECP_BAD_INPUT_DATA + MBEDTLS_ERR_ASN1_UNEXPECTED_TAG:
    case MBEDTLS_ERR_ECP_BAD_INPUT_DATA + MBEDTLS_ERR_ASN1_INVALID_LENGTH:
    case MBEDTLS_ERR_ECP_BAD_INPUT_DATA + MBEDTLS_ERR_ASN1_LENGTH_MISMATCH:
    case MBEDTLS_ERR_ECP_BAD_INPUT_DATA + MBEDTLS_ERR_ASN1_INVALID_DATA: return true;
    default: return false;
  }
}

}  // namespace

const update::SigningKeys& signingKeys() {
  return kSigningKeys;
}

hal::Verdict EcdsaVerifier::verify(const uint8_t* key, const uint8_t* digest, const uint8_t* sig,
                                   size_t sigLen) {
  constexpr mbedtls_ecp_group_id kCurve = MBEDTLS_ECP_DP_SECP256R1;
  Ecdsa e;
  const bool keyReady = mbedtls_ecp_group_load(&e.group, kCurve) == 0 &&
                        mbedtls_ecp_point_read_binary(&e.group, &e.point, key, update::kPublicKeySize) == 0 &&
                        mbedtls_ecp_check_pubkey(&e.group, &e.point) == 0 &&
                        mbedtls_ecp_set_public_key(kCurve, &e.ctx, &e.point) == 0;
  if (!keyReady) return hal::Verdict::kFailed;
  const int err = mbedtls_ecdsa_read_signature(&e.ctx, digest, util::kSha256Size, sig, sigLen);
  if (err == 0) return hal::Verdict::kValid;
  return wrongSignature(err) ? hal::Verdict::kWrong : hal::Verdict::kFailed;
}

}  // namespace platform
