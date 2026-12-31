#pragma once
// AES-256-GCM of mbedTLS (the AES part in hardware). The data may be in PSRAM: it goes through two small
// buffers on the stack, so that the hardware never has to read or write there.

#include <mbedtls/gcm.h>
#include <mbedtls/platform_util.h>

#include <cstring>

#include "hal/aead.h"
#include "platform/watchdog.h"

namespace platform {

class AesGcm final : public hal::IAead {
 public:
  bool seal(const uint8_t* key, const uint8_t* nonce, const uint8_t* aad, size_t aadLen, uint8_t* data,
            size_t len, uint8_t* tag) override {
    return run(MBEDTLS_GCM_ENCRYPT, key, nonce, aad, aadLen, data, len, tag);
  }
  bool open(const uint8_t* key, const uint8_t* nonce, const uint8_t* aad, size_t aadLen, uint8_t* data,
            size_t len, const uint8_t* tag) override {
    uint8_t expected[kTag], different = 0;
    const bool ok = run(MBEDTLS_GCM_DECRYPT, key, nonce, aad, aadLen, data, len, expected);
    for (size_t i = 0; i < kTag; i++) different |= expected[i] ^ tag[i];
    if (ok && !different) return true;
    if (len) mbedtls_platform_zeroize(data, len);
    return false;
  }

 private:
  static constexpr size_t kPiece = 512;  // a multiple of 16: only the last piece may be another size

  static bool run(int mode, const uint8_t* key, const uint8_t* nonce, const uint8_t* aad, size_t aadLen,
                  uint8_t* data, size_t len, uint8_t* tag) {
    mbedtls_gcm_context ctx;
    mbedtls_gcm_init(&ctx);
    uint8_t in[kPiece], out[kPiece];
    size_t n = 0;
    bool ok = mbedtls_gcm_setkey(&ctx, MBEDTLS_CIPHER_ID_AES, key, 8 * kKey) == 0 &&
              mbedtls_gcm_starts(&ctx, mode, nonce, kNonce) == 0 &&
              mbedtls_gcm_update_ad(&ctx, aad, aadLen) == 0;
    for (size_t at = 0; ok && at < len; at += kPiece) {
      const size_t piece = len - at < kPiece ? len - at : kPiece;
      memcpy(in, data + at, piece);
      ok = mbedtls_gcm_update(&ctx, in, piece, out, sizeof(out), &n) == 0 && n == piece;
      if (ok) memcpy(data + at, out, piece);
      if (at % (128 * kPiece) == 0) feedWatchdog();
    }
    // What it says about `n` doesn't count: the ESP32-S3's own version never writes it (test_aes_gcm.py).
    ok = ok && mbedtls_gcm_finish(&ctx, nullptr, 0, &n, tag, kTag) == 0;
    mbedtls_gcm_free(&ctx);
    mbedtls_platform_zeroize(in, sizeof(in));
    mbedtls_platform_zeroize(out, sizeof(out));
    return ok;
  }
};

}  // namespace platform
