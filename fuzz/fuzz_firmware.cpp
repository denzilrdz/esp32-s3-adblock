// libFuzzer target: a firmware upload's end, read by update::SignedFile. However the file is cut into
// pieces, the answer is the same; only a complete trailer reaches the verifier; and what comes out as
// target and version is always well-formed.

#include <cstddef>
#include <cstdint>
#include <cstring>

#include "update/signature.h"

namespace {

struct Accept final : hal::ISignatureVerifier {
  hal::Verdict verify(const uint8_t*, const uint8_t* d, const uint8_t* sig, size_t len) override {
    if (len < 8 || len > 72 || sig[0] != 0x30 || sig[1] + 2u != len) __builtin_trap();
    memcpy(digest, d, sizeof(digest));
    calls++;
    return hal::Verdict::kValid;
  }
  uint8_t digest[32] = {};
  int calls = 0;
};

}  // namespace

extern "C" int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size) {
  if (size < 2) return 0;
  const size_t step = data[0] + 1u;
  data++;
  size--;
  static const uint8_t key[update::kPublicKeySize] = {4};
  const update::SigningKeys keys{key, nullptr};
  update::SignedFile whole, pieces;
  Accept a, b;
  whole.feed(data, size);
  for (size_t i = 0, n = step; i < size; i += n, n = (n * 5 + step) % 300 + 1) {
    if (n > size - i) n = size - i;
    pieces.feed(data + i, n);
  }
  const update::Signature found = whole.check(keys, a);
  if (pieces.check(keys, b) != found || a.calls != b.calls) __builtin_trap();
  if (memcmp(a.digest, b.digest, sizeof(a.digest)) != 0) __builtin_trap();
  const bool ok = found == update::Signature::kMain;
  if (ok != (a.calls == 1) || (ok && size < update::kTrailerSize)) __builtin_trap();
  uint16_t v[3];
  if (ok != update::validTarget(whole.target()) || ok != update::parseVersion(whole.version(), v))
    __builtin_trap();
  if (strcmp(whole.target(), pieces.target()) != 0 || strcmp(whole.version(), pieces.version()) != 0)
    __builtin_trap();
  if (!ok && !update::signatureProblem(found, whole, "esp32s3", "1.0.0", update::Allow::kOlder))
    __builtin_trap();
  return 0;
}
