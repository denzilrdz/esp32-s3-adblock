#include "update/signature.h"

#include <cstring>

namespace update {

namespace {

constexpr char kMagic[] = "S3ADBLOCK-SIG-1\n";
constexpr size_t kFormatAt = 14;  // the "1"
constexpr size_t kDomainField = 32;
constexpr char kDomain[kDomainField] = "esp32-s3-adblock firmware v1";  // the rest is NUL
constexpr size_t kMaxDer = 72;  // two numbers of up to 33 bytes, each with 2 bytes in front, and 2 for all
static_assert(sizeof(kMagic) - 1 == kMagicField, "trailer layout");

bool allZero(const uint8_t* p, size_t len) {
  for (size_t i = 0; i < len; i++)
    if (p[i]) return false;
  return true;
}

// A name field as text. False if there is no NUL, or something behind the first one.
bool readName(const uint8_t* field, char out[kNameField]) {
  memcpy(out, field, kNameField);
  if (out[kNameField - 1]) return false;
  const size_t n = strlen(out);
  return allZero(field + n, kNameField - n);
}

// Length of the DER signature at the start of the field, 0 if that can't be one.
size_t derLength(const uint8_t* field) {
  const size_t n = static_cast<size_t>(field[1]) + 2;
  if (field[0] != 0x30 || n < 8 || n > kMaxDer) return 0;
  return allZero(field + n, kSignatureField - n) ? n : 0;
}

bool isNewerFormat(const uint8_t* magic) {
  return memcmp(magic, kMagic, kFormatAt) == 0 && magic[kFormatAt] >= '2' && magic[kFormatAt] <= '9' &&
         magic[kFormatAt + 1] == '\n';
}

}  // namespace

Allow parseAllow(const char* text) {
  if (strcmp(text, "older") == 0) return Allow::kOlder;
  if (strcmp(text, "unsigned") == 0) return Allow::kUnsigned;
  return Allow::kSigned;
}

bool parseVersion(const char* text, uint16_t out[3]) {
  for (int part = 0; part < 3; part++) {
    uint16_t v = 0;
    int digits = 0;
    for (; *text >= '0' && *text <= '9'; text++) {
      if (++digits > 4) return false;
      v = static_cast<uint16_t>(v * 10 + (*text - '0'));
    }
    if (!digits || *text != (part < 2 ? '.' : '\0')) return false;
    if (part < 2) text++;
    out[part] = v;
  }
  return true;
}

void SignedFile::feed(const uint8_t* data, size_t len) {
  if (!len) return;
  const size_t total = have_ + len;
  if (total <= kTrailerSize) {
    memcpy(tail_ + have_, data, len);
    have_ = total;
    return;
  }
  const size_t out = total - kTrailerSize;  // so many bytes are surely before the trailer
  const size_t fromTail = out < have_ ? out : have_;
  const size_t fromData = out - fromTail;
  hash_.update(tail_, fromTail);
  hash_.update(data, fromData);
  memmove(tail_, tail_ + fromTail, have_ - fromTail);
  memcpy(tail_ + (have_ - fromTail), data + fromData, len - fromData);
  have_ = kTrailerSize;
}

Signature SignedFile::check(const SigningKeys& keys, hal::ISignatureVerifier& verifier) {
  target_[0] = version_[0] = '\0';
  if (have_ < kMagicField) return Signature::kMissing;
  const uint8_t* const magic = tail_ + have_ - kMagicField;
  if (isNewerFormat(magic)) return Signature::kNewer;
  if (have_ < kTrailerSize || memcmp(magic, kMagic, kMagicField) != 0) return Signature::kMissing;

  const uint8_t* const sig = tail_ + 2 * kNameField;
  const size_t sigLen = derLength(sig);
  char target[kNameField], version[kNameField];
  uint16_t numbers[3];
  if (!sigLen || !readName(tail_, target) || !validTarget(target) || !readName(tail_ + kNameField, version) ||
      !parseVersion(version, numbers))
    return Signature::kWrong;

  uint8_t image[util::kSha256Size], digest[util::kSha256Size];
  hash_.finish(image);
  util::Sha256 message;
  message.update(reinterpret_cast<const uint8_t*>(kDomain), kDomainField);
  message.update(tail_, 2 * kNameField);
  message.update(image, sizeof(image));
  message.finish(digest);

  Signature found = Signature::kWrong;
  const auto tryKey = [&](const uint8_t* key, Signature valid) {
    if (!key) return false;
    const hal::Verdict v = verifier.verify(key, digest, sig, sigLen);
    if (v == hal::Verdict::kValid)
      found = valid;
    else if (v != hal::Verdict::kWrong)
      found = Signature::kFailed;  // stays if the other key doesn't fit: it might have been this one
    return v == hal::Verdict::kValid;
  };
  if (!tryKey(keys.main, Signature::kMain) && !tryKey(keys.spare, Signature::kSpare)) return found;
  memcpy(target_, target, sizeof(target_));
  memcpy(version_, version, sizeof(version_));
  return found;
}

const char* signatureProblem(Signature found, const SignedFile& file, const char* runningTarget,
                             const char* runningVersion, Allow allow) {
  if (allow == Allow::kUnsigned) return nullptr;
  if (found == Signature::kMissing) return "This file isn't signed by the project. Nothing changed.";
  if (found == Signature::kNewer)
    return "This file is made for a newer version: this one can't check its signature. Nothing changed.";
  if (found == Signature::kWrong)
    return "The signature doesn't match: the file was changed, or somebody else signed it. Nothing changed.";
  if (found == Signature::kFailed)
    return "The signature couldn't be checked, probably because memory is short. Nothing changed; try again.";
  if (strcmp(file.target(), runningTarget) != 0)
    return "This file is for another kind of board. Nothing changed.";
  uint16_t is[3], has[3];
  // A fork may call its versions as it likes: then there is nothing to compare.
  if (allow == Allow::kOlder || !parseVersion(file.version(), is) || !parseVersion(runningVersion, has))
    return nullptr;
  for (int i = 0; i < 3; i++) {
    if (is[i] > has[i]) return nullptr;
    if (is[i] < has[i]) return "This version is older than the one you have. Nothing changed.";
  }
  return nullptr;
}

}  // namespace update
