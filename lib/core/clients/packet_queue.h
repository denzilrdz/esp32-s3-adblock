#pragma once
// A few packets from the network's thread for a slower task. Fixed memory, no lock and no waiting:
// when it is full, or too many come in a second, they are dropped. One writer and one reader.
//
// Only plain loads and stores of the counters, no exchange: it may be in PSRAM.

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <cstring>

namespace clients {

struct Packet {
  const uint8_t* data = nullptr;
  size_t len = 0;
  uint32_t from = 0;                    // IPv4, network byte order
  uint8_t mac[6] = {0, 0, 0, 0, 0, 0};  // of the sender; zeros: unknown
};

template <size_t kSlots, size_t kBytes>
class PacketQueue {
 public:
  static constexpr uint32_t kPerSecond = 16;

  // Writer: room for `len` bytes, or null. What was written there counts after publish(), and only then
  // uses up a place: look at it first.
  uint8_t* claim(size_t len, uint32_t nowMs) {
    if (len > kBytes) return nullptr;
    if (nowMs - secondMs_ >= 1000) {
      secondMs_ = nowMs;
      inSecond_ = 0;
    }
    const uint32_t w = written_.load(std::memory_order_relaxed);
    if (inSecond_ >= kPerSecond || w - read_.load(std::memory_order_acquire) >= kSlots) return nullptr;
    return slots_[w % kSlots].data;
  }
  void publish(size_t len, uint32_t from = 0, const uint8_t* mac = nullptr) {
    static constexpr uint8_t kUnknown[6] = {0};
    inSecond_++;
    const uint32_t w = written_.load(std::memory_order_relaxed);
    slots_[w % kSlots].len = len;
    slots_[w % kSlots].from = from;
    memcpy(slots_[w % kSlots].mac, mac ? mac : kUnknown, 6);
    written_.store(w + 1, std::memory_order_release);
  }

  // Reader: the oldest packet, valid until pop(). False: none.
  bool front(Packet& out) const {
    const uint32_t r = read_.load(std::memory_order_relaxed);
    if (r == written_.load(std::memory_order_acquire)) return false;
    const Slot& s = slots_[r % kSlots];
    out.data = s.data;
    out.len = s.len;
    out.from = s.from;
    memcpy(out.mac, s.mac, 6);
    return true;
  }
  void pop() { read_.store(read_.load(std::memory_order_relaxed) + 1, std::memory_order_release); }

 private:
  static_assert(kSlots && (kSlots & (kSlots - 1)) == 0, "a power of two: the counters wrap");
  struct Slot {
    size_t len = 0;
    uint32_t from = 0;
    uint8_t mac[6] = {0};
    uint8_t data[kBytes];
  };
  Slot slots_[kSlots];
  std::atomic<uint32_t> written_{0}, read_{0};
  uint32_t secondMs_ = 0, inSecond_ = 0;  // writer
};

}  // namespace clients
