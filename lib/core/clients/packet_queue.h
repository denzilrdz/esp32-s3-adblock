#pragma once
// A few packets from the network's thread for a slower task. Fixed memory, no lock and no waiting:
// when it is full, or too many come in a second, they are dropped. One writer and one reader.
//
// Only plain loads and stores of the counters, no exchange: it may be in PSRAM.

#include <atomic>
#include <cstddef>
#include <cstdint>

namespace clients {

struct Packet {
  const uint8_t* data = nullptr;
  size_t len = 0;
  uint32_t from = 0;  // IPv4, network byte order
};

template <size_t kSlots, size_t kBytes>
class PacketQueue {
 public:
  static constexpr uint32_t kPerSecond = 16;

  // Writer: room for `len` bytes, or null. What was written there counts after publish().
  uint8_t* claim(size_t len, uint32_t nowMs) {
    if (len > kBytes) return nullptr;
    if (nowMs - secondMs_ >= 1000) {
      secondMs_ = nowMs;
      inSecond_ = 0;
    }
    const uint32_t w = written_.load(std::memory_order_relaxed);
    if (inSecond_ >= kPerSecond || w - read_.load(std::memory_order_acquire) >= kSlots) return nullptr;
    inSecond_++;
    return slots_[w % kSlots].data;
  }
  void publish(size_t len, uint32_t from) {
    const uint32_t w = written_.load(std::memory_order_relaxed);
    slots_[w % kSlots].len = len;
    slots_[w % kSlots].from = from;
    written_.store(w + 1, std::memory_order_release);
  }

  // Reader: the oldest packet, valid until pop(). False: none.
  bool front(Packet& out) const {
    const uint32_t r = read_.load(std::memory_order_relaxed);
    if (r == written_.load(std::memory_order_acquire)) return false;
    const Slot& s = slots_[r % kSlots];
    out = {s.data, s.len, s.from};
    return true;
  }
  void pop() { read_.store(read_.load(std::memory_order_relaxed) + 1, std::memory_order_release); }

 private:
  static_assert(kSlots && (kSlots & (kSlots - 1)) == 0, "a power of two: the counters wrap");
  struct Slot {
    size_t len = 0;
    uint32_t from = 0;
    uint8_t data[kBytes];
  };
  Slot slots_[kSlots];
  std::atomic<uint32_t> written_{0}, read_{0};
  uint32_t secondMs_ = 0, inSecond_ = 0;  // writer
};

}  // namespace clients
