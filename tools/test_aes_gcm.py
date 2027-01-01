"""src/platform/aes_gcm.h on the computer, with an mbedTLS that behaves like Espressif's on the ESP32-S3:
its finish never writes the output length (ESP-IDF 5.5.5, esp_aes_gcm_finish()). The results are compared
with the software cipher of the simulated board, which test_follow checks with known answers.
"""

import pathlib
import shutil
import subprocess
import tempfile
import unittest

ROOT = pathlib.Path(__file__).resolve().parent.parent

GCM_H = r"""
#pragma once
#include <string>
#include "sim_board/soft_gcm.h"
enum { MBEDTLS_GCM_DECRYPT = 0, MBEDTLS_GCM_ENCRYPT = 1, MBEDTLS_CIPHER_ID_AES = 2 };
struct mbedtls_gcm_context { std::string key, nonce, aad, plain; int mode; };
inline void mbedtls_gcm_init(mbedtls_gcm_context*) {}
inline void mbedtls_gcm_free(mbedtls_gcm_context*) {}
inline std::string str(const unsigned char* p, size_t n) { return {reinterpret_cast<const char*>(p), n}; }
inline const uint8_t* raw(const std::string& s) { return reinterpret_cast<const uint8_t*>(s.data()); }
inline int mbedtls_gcm_setkey(mbedtls_gcm_context* c, int, const unsigned char* k, unsigned bits) {
  c->key = str(k, bits / 8);
  return bits == 256 ? 0 : -1;
}
inline int mbedtls_gcm_starts(mbedtls_gcm_context* c, int mode, const unsigned char* iv, size_t n) {
  c->mode = mode;
  c->nonce = str(iv, n);
  return 0;
}
inline int mbedtls_gcm_update_ad(mbedtls_gcm_context* c, const unsigned char* p, size_t n) {
  c->aad = str(p, n);
  return 0;
}
inline void sealed(const mbedtls_gcm_context* c, std::string& data, uint8_t* tag) {
  sim::SoftGcm gcm;
  gcm.seal(raw(c->key), raw(c->nonce), raw(c->aad), c->aad.size(), reinterpret_cast<uint8_t*>(&data[0]),
           data.size(), tag);
}
inline int mbedtls_gcm_update(mbedtls_gcm_context* c, const unsigned char* in, size_t n, unsigned char* out,
                              size_t cap, size_t* written) {
  if (n > cap || c->plain.size() % 16) return -1;
  uint8_t tag[16];
  std::string stream(c->plain.size() + n, 0);
  sealed(c, stream, tag);
  for (size_t i = 0; i < n; i++) out[i] = in[i] ^ static_cast<uint8_t>(stream[c->plain.size() + i]);
  c->plain += str(c->mode == MBEDTLS_GCM_ENCRYPT ? in : out, n);
  *written = n;
  return 0;
}
inline int mbedtls_gcm_finish(mbedtls_gcm_context* c, unsigned char*, size_t, size_t*, unsigned char* tag,
                              size_t n) {
  std::string data = c->plain;
  sealed(c, data, tag);
  return n == 16 ? 0 : -1;
}
"""

MAIN = r"""
#include <cstdio>
#include "../src/platform/aes_gcm.h"  // from tools/
#define CHECK(x) if (!(x)) return printf("%s with %zu bytes\n", #x, len), 1
int main() {
  uint8_t key[32], nonce[12], aad[20];
  for (int i = 0; i < 32; i++) key[i] = static_cast<uint8_t>(i * 7);
  for (int i = 0; i < 12; i++) nonce[i] = static_cast<uint8_t>(i + 100);
  for (int i = 0; i < 20; i++) aad[i] = static_cast<uint8_t>(i);
  for (size_t len : {0, 1, 16, 120, 511, 512, 513, 1024, 5000}) {
    std::string text(len, 0);
    for (size_t i = 0; i < len; i++) text[i] = static_cast<char>(i * 31);
    std::string a = text, b = text;
    auto* pa = reinterpret_cast<uint8_t*>(&a[0]);
    auto* pb = reinterpret_cast<uint8_t*>(&b[0]);
    uint8_t ta[16], tb[16];
    platform::AesGcm board;
    sim::SoftGcm soft;
    CHECK(board.seal(key, nonce, aad, sizeof(aad), pa, len, ta));
    CHECK(soft.seal(key, nonce, aad, sizeof(aad), pb, len, tb));
    CHECK(a == b && memcmp(ta, tb, 16) == 0);
    CHECK(board.open(key, nonce, aad, sizeof(aad), pa, len, ta) && a == text);
    tb[15] ^= 1;
    CHECK(!board.open(key, nonce, aad, sizeof(aad), pb, len, tb) && b == std::string(len, 0));
  }
  puts("ok");
}
"""


@unittest.skipUnless(shutil.which("c++"), "needs a C++ compiler")
class AesGcmTest(unittest.TestCase):
    def test_against_the_software_cipher(self):
        with tempfile.TemporaryDirectory() as folder:
            tmp = pathlib.Path(folder)
            for name, text in {
                "mbedtls/gcm.h": GCM_H,
                "mbedtls/platform_util.h": "#pragma once\n#include <cstring>\n"
                "inline void mbedtls_platform_zeroize(void* p, size_t n) { memset(p, 0, n); }\n",
                "platform/watchdog.h": "#pragma once\n"
                "namespace platform { inline void feedWatchdog() {} }\n",
                "main.cpp": MAIN,
            }.items():
                (tmp / name).parent.mkdir(exist_ok=True)
                (tmp / name).write_text(text)
            program = tmp / "test"
            subprocess.run(
                ["c++", "-std=gnu++17", "-g", "-fsanitize=address,undefined"]
                + ["-fno-sanitize-recover=all", f"-I{tmp}", f"-I{ROOT}/lib/core"]
                + [f"-I{ROOT}/tools", str(tmp / "main.cpp"), "-o", str(program)],
                check=True,
            )
            r = subprocess.run([program], capture_output=True, text=True, timeout=60)
            self.assertEqual((r.returncode, r.stdout), (0, "ok\n"), r.stderr)


if __name__ == "__main__":
    unittest.main()
