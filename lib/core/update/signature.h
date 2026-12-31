#pragma once
// Is this firmware from the project, and for this board? (ARCHITECTURE.md §9, Signed updates)
//
// A release file ends with a trailer. Versions before 1.0.0 ignore it, as the image says itself how long it
// is:
//    0  16  the target, "esp32s3" (FW_TARGET in platformio.ini)
//   16  16  the version, "1.0.0"
//   32  80  ECDSA P-256 signature (DER, as openssl writes it)
//  112  16  "S3ADBLOCK-SIG-1\n"; last, so that a later format can have another length
// Each field is filled up with NULs, and nothing else. Signed is the SHA-256 of these 96 bytes:
// "esp32-s3-adblock firmware v1" filled up with NULs to 32, target and version field as above, the SHA-256
// of everything before the trailer.
// Written by the job `sign` in .github/workflows/release.yml, read there by tools/firmware_signature.py.

#include <cstddef>
#include <cstdint>

#include "hal/signature_verifier.h"
#include "util/sha256.h"

namespace update {

constexpr size_t kNameField = 16;  // target, version
constexpr size_t kSignatureField = 80;
constexpr size_t kMagicField = 16;
constexpr size_t kTrailerSize = 2 * kNameField + kSignatureField + kMagicField;
constexpr size_t kPublicKeySize = 65;

// The project's public keys (signing/*.pub.pem). A release is signed with the first; the second is there for
// the day when the first is lost. Both nullptr: a build without keys, which accepts every firmware.
struct SigningKeys {
  const uint8_t* main = nullptr;
  const uint8_t* spare = nullptr;
  bool any() const { return main || spare; }
};

enum class Signature : uint8_t {
  kMissing,  // no trailer
  kNewer,    // a later format, which this version can't check
  kWrong,    // damaged, changed, or made with another key
  kFailed,   // couldn't be checked (out of memory): never accepted as signed
  kMain,     // the project's, with the main key
  kSpare,    // ... with the spare key
};

// What the owner has agreed to, after a question. Each one includes those before it.
enum class Allow : uint8_t {
  kSigned,    // nothing: signed by the project for this board, and not older than what runs
  kOlder,     // an older version of the project
  kUnsigned,  // any firmware that starts on this chip
};
Allow parseAllow(const char* text);  // "older", "unsigned"; anything else is kSigned

// "1.20.3" and nothing else. Numbers of up to 4 digits.
bool parseVersion(const char* text, uint16_t out[3]);

// 1 to 15 of a-z, 0-9 and "-".
constexpr bool validTarget(const char* text) {
  size_t n = 0;
  for (; text[n]; n++) {
    const char c = text[n];
    if (n == kNameField - 1 || !((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '-')) return false;
  }
  return n > 0;
}

// Reads the file while it is written to flash. The last 128 bytes seen are held back: they may be the
// trailer.
class SignedFile {
 public:
  void feed(const uint8_t* data, size_t len);
  // At the end of the file, once.
  Signature check(const SigningKeys& keys, hal::ISignatureVerifier& verifier);
  // As signed; "" unless check() found a signature of the project.
  const char* target() const { return target_; }
  const char* version() const { return version_; }

 private:
  util::Sha256 hash_;
  uint8_t tail_[kTrailerSize] = {};
  size_t have_ = 0;
  char target_[kNameField] = "", version_[kNameField] = "";
};

// Why this file must not be installed: a text for the owner, or nullptr. `file` after its check().
const char* signatureProblem(Signature found, const SignedFile& file, const char* runningTarget,
                             const char* runningVersion, Allow allow);

}  // namespace update
