#pragma once
// AES-256-GCM in plain C++ for computers without mbedTLS: the simulated board and the native tests. Slow
// and not hardened against timing, so it is never part of the firmware. test_follow checks it against
// the test cases of the GCM specification.

#include <cstddef>
#include <cstdint>
#include <cstring>

#include "hal/aead.h"

namespace sim {

class SoftGcm final : public hal::IAead {
 public:
  bool seal(const uint8_t* key, const uint8_t* nonce, const uint8_t* aad, size_t aadLen, uint8_t* data,
            size_t len, uint8_t* tag) override {
    start(key, nonce);
    crypt(data, len);
    finish(aad, aadLen, data, len, tag);
    return true;
  }
  bool open(const uint8_t* key, const uint8_t* nonce, const uint8_t* aad, size_t aadLen, uint8_t* data,
            size_t len, const uint8_t* tag) override {
    uint8_t expected[16], diff = 0;
    start(key, nonce);
    finish(aad, aadLen, data, len, expected);
    for (size_t i = 0; i < 16; i++) diff |= expected[i] ^ tag[i];
    if (diff) {
      if (len) memset(data, 0, len);
      return false;
    }
    crypt(data, len);
    return true;
  }

 private:
  struct Block {
    uint64_t hi = 0, lo = 0;
  };

  static uint8_t twice(uint8_t v) { return static_cast<uint8_t>(v << 1 ^ (v & 0x80 ? 0x1b : 0)); }
  static uint8_t rot(uint8_t v, int n) { return static_cast<uint8_t>(v << n | v >> (8 - n)); }

  static const uint8_t* sbox() {
    static const Table t;
    return t.s;
  }
  struct Table {
    uint8_t s[256];
    Table() {
      uint8_t p = 1, q = 1;  // q is always 1 / p
      do {
        p = static_cast<uint8_t>(p ^ twice(p));
        q = static_cast<uint8_t>(q ^ q << 1);
        q = static_cast<uint8_t>(q ^ q << 2);
        q = static_cast<uint8_t>(q ^ q << 4);
        if (q & 0x80) q ^= 9;
        s[p] = static_cast<uint8_t>(q ^ rot(q, 1) ^ rot(q, 2) ^ rot(q, 3) ^ rot(q, 4) ^ 0x63);
      } while (p != 1);
      s[0] = 0x63;
    }
  };

  void encrypt(const uint8_t* in, uint8_t* out) const {
    const uint8_t* s = sbox();
    uint8_t a[16];
    for (int i = 0; i < 16; i++) a[i] = in[i] ^ round_[i];
    for (int r = 1; r <= 14; r++) {
      uint8_t b[16];
      for (int c = 0; c < 4; c++)
        for (int i = 0; i < 4; i++) b[4 * c + i] = s[a[4 * ((c + i) % 4) + i]];
      for (int c = 0; c < 4; c++) {
        const uint8_t* x = b + 4 * c;
        const uint8_t all = x[0] ^ x[1] ^ x[2] ^ x[3];
        for (int i = 0; i < 4; i++) {
          const uint8_t mixed = r == 14 ? x[i] : static_cast<uint8_t>(x[i] ^ all ^ twice(x[i] ^ x[(i + 1) % 4]));
          a[4 * c + i] = mixed ^ round_[16 * r + 4 * c + i];
        }
      }
    }
    memcpy(out, a, 16);
  }

  static Block load(const uint8_t* p) {
    Block b;
    for (int i = 0; i < 8; i++) b.hi = b.hi << 8 | p[i], b.lo = b.lo << 8 | p[i + 8];
    return b;
  }
  static Block shifted(Block v) {
    const bool carry = v.lo & 1;
    v.lo = v.lo >> 1 | v.hi << 63;
    v.hi >>= 1;
    if (carry) v.hi ^= 0xe100000000000000ULL;
    return v;
  }

  void start(const uint8_t* key, const uint8_t* nonce) {
    memcpy(round_, key, 32);
    uint8_t rcon = 1;
    for (int i = 32; i < 240; i += 4) {
      uint8_t t[4];
      memcpy(t, round_ + i - 4, 4);
      if (i % 32 == 0) {
        const uint8_t first = t[0];
        t[0] = sbox()[t[1]] ^ rcon;
        t[1] = sbox()[t[2]];
        t[2] = sbox()[t[3]];
        t[3] = sbox()[first];
        rcon = twice(rcon);
      } else if (i % 32 == 16) {
        for (uint8_t& v : t) v = sbox()[v];
      }
      for (int k = 0; k < 4; k++) round_[i + k] = round_[i - 32 + k] ^ t[k];
    }
    const uint8_t zero[16] = {0};
    uint8_t h[16];
    encrypt(zero, h);
    // byte_[v]: v (bit 7 is the first) times h.
    Block p = load(h);
    for (Block& b : byte_) b = Block();
    for (int bit = 0x80; bit; bit >>= 1, p = shifted(p))
      for (int v = 0; v < 256; v++)
        if (v & bit) byte_[v].hi ^= p.hi, byte_[v].lo ^= p.lo;
    memset(counter_, 0, 16);
    memcpy(counter_, nonce, 12);
    counter_[15] = 1;
    encrypt(counter_, mask_);
  }

  void crypt(uint8_t* data, size_t len) {
    uint8_t stream[16];
    for (size_t i = 0; i < len; i++) {
      if (i % 16 == 0) {
        for (int k = 15; k >= 12 && ++counter_[k] == 0; k--) {
        }
        encrypt(counter_, stream);
      }
      data[i] ^= stream[i % 16];
    }
  }

  void absorb(Block& y, const uint8_t* p, size_t len) const {
    for (; len; p += 16) {
      uint8_t b[16] = {0};
      const size_t n = len < 16 ? len : 16;
      memcpy(b, p, n);
      len -= n;
      const Block x = load(b);
      y.hi ^= x.hi, y.lo ^= x.lo;
      multiply(y);
    }
  }
  void multiply(Block& y) const {
    Block z;
    for (int i = 0; i < 16; i++) {
      if (i)
        for (int k = 0; k < 8; k++) z = shifted(z);
      const uint8_t v = static_cast<uint8_t>(i < 8 ? y.lo >> (8 * i) : y.hi >> (8 * (i - 8)));
      z.hi ^= byte_[v].hi, z.lo ^= byte_[v].lo;
    }
    y = z;
  }

  void finish(const uint8_t* aad, size_t aadLen, const uint8_t* data, size_t len, uint8_t* tag) const {
    Block y;
    absorb(y, aad, aadLen);
    absorb(y, data, len);
    y.hi ^= static_cast<uint64_t>(aadLen) * 8, y.lo ^= static_cast<uint64_t>(len) * 8;
    multiply(y);
    for (int i = 0; i < 8; i++) {
      tag[i] = static_cast<uint8_t>(y.hi >> (56 - 8 * i)) ^ mask_[i];
      tag[i + 8] = static_cast<uint8_t>(y.lo >> (56 - 8 * i)) ^ mask_[i + 8];
    }
  }

  uint8_t round_[240], counter_[16], mask_[16];
  Block byte_[256];
};

}  // namespace sim
