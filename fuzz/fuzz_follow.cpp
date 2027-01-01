// libFuzzer target: what a stranger on the LAN can send to a blocker that is followed, or answer to one
// that follows (lib/core/follow): address, key, HTTP head, request and reply. The cipher is one that
// accepts everything, so that what is inside gets tested too; the settings file in a reply is the
// target `settings`.

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <string>

#include "follow/exchange.h"
#include "follow/key.h"
#include "follow/wire.h"

namespace {

struct OpenCipher final : hal::IAead {
  bool seal(const uint8_t*, const uint8_t*, const uint8_t*, size_t, uint8_t*, size_t, uint8_t* tag) override {
    memset(tag, 0, kTag);
    return true;
  }
  bool open(const uint8_t*, const uint8_t*, const uint8_t*, size_t, uint8_t*, size_t,
            const uint8_t*) override {
    return true;
  }
};

// Whatever is there, a piece at a time.
struct Peer final : hal::ILink {
  std::string data;
  size_t at = 0, piece = 1;
  bool resolve(const char*, uint32_t& ip) override {
    ip = 0xC0A80105;
    return true;
  }
  bool open(uint32_t) override { return true; }
  int write(const char*, size_t len) override { return static_cast<int>(len); }
  int read(char* out, size_t cap) override {
    const size_t n = std::min({cap, piece, data.size() - at});
    memcpy(out, data.data() + at, n);
    at += n;
    return static_cast<int>(n);
  }
  void close() override {}
};

struct Clock final : hal::IClock {
  mutable uint64_t now = 0;
  uint64_t monotonicMs() const override { return now++; }
  bool wallClockSynced() const override { return false; }
  int64_t unixTime() const override { return 0; }
  util::CivilTime localTimeAt(int64_t) const override { return {}; }
};

template <size_t N>
bool ended(const char (&text)[N]) {
  return memchr(text, 0, N) != nullptr;
}

void must(bool ok) {
  if (!ok) __builtin_trap();
}

}  // namespace

extern "C" int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size) {
  if (size < 2) return 0;
  const uint8_t what = data[0] % 5, piece = data[1];
  std::string in(reinterpret_cast<const char*>(data) + 2, size - 2);
  OpenCipher cipher;
  const follow::DirectionKeys keys = {};
  const uint8_t challenge[follow::kChallenge] = {0};
  switch (what) {
    case 0: {
      char address[follow::kMaxAddress + 1];
      if (follow::parseAddress(in.data(), in.size(), address)) {
        char again[follow::kMaxAddress + 1];
        must(ended(address) && follow::parseAddress(address, strlen(address), again) &&
             strcmp(address, again) == 0);
      }
      break;
    }
    case 1: {
      follow::PairingKey key, again;
      if (follow::parseKey(in.data(), in.size(), key)) {
        char text[follow::kKeyText];
        follow::formatKey(key, text);
        must(ended(text) && follow::parseKey(text, strlen(text), again) &&
             memcmp(key.bytes, again.bytes, follow::kKeyBytes) == 0);
      }
      break;
    }
    case 2: {
      follow::Request r;
      (void)follow::otherFormat(in.data(), in.size());
      if (follow::openRequest(cipher, keys, in.data(), in.size(), r)) must(ended(r.version) && ended(r.host));
      break;
    }
    case 3: {
      follow::ReplyHead head;
      const char* text = nullptr;
      size_t len = 0;
      if (follow::openReply(cipher, keys, challenge, in.data(), in.size(), head, text, len)) {
        must(ended(head.version));
        if (len) must(text >= in.data() && text + len <= in.data() + in.size());
      }
      break;
    }
    default: {
      Peer peer;
      peer.data = in;
      peer.piece = piece + 1u;
      Clock clock;
      follow::Answer answer;
      const auto how = follow::exchange(peer, clock, 1000, "192.168.1.5", 0xC0A80106, "m=00", 4,
                                        util::Memory{malloc, free}, answer);
      if (how == follow::Exchange::kOk && answer.http == 200) must(answer.body.size() <= in.size());
      break;
    }
  }
  return 0;
}
