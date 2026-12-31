#pragma once
// Is the Wi-Fi signal weak? One reading says little, it jumps by several dB: an average has to stay
// below the limit for minutes, and above a higher one for as long before the warning ends.

#include <cstdint>

namespace diag {

class WifiSignal {
 public:
  static constexpr int kWeakBelowDbm = -75;
  static constexpr int kFineAboveDbm = -70;
  static constexpr uint32_t kHoldMs = 5 * 60 * 1000;
  static constexpr uint32_t kSampleMs = 10000;  // how often to call sample()

  // Only while connected. Time without a connection doesn't count, but doesn't start the
  // minutes again either: a weak link is often lost.
  void sample(int rssi, uint32_t nowMs) {
    if (rssi >= 0) return;  // no reading
    const uint32_t step = any_ ? nowMs - lastMs_ : 0;
    lastMs_ = nowMs;
    average16_ = any_ ? average16_ + (rssi * 16 - average16_) / 8 : rssi * 16;
    any_ = true;
    const bool other = weak_ ? average16_ > kFineAboveDbm * 16 : average16_ < kWeakBelowDbm * 16;
    if (!other) {
      forMs_ = 0;
      return;
    }
    forMs_ += step < 2 * kSampleMs ? step : 2 * kSampleMs;
    if (forMs_ < kHoldMs) return;
    weak_ = !weak_;
    forMs_ = 0;
  }
  bool weak() const { return weak_; }
  int average() const { return average16_ / 16; }  // dBm

 private:
  bool any_ = false, weak_ = false;
  int average16_ = 0;  // sixteenths of a dB
  uint32_t lastMs_ = 0;
  uint32_t forMs_ = 0;  // on the other side of the limit
};

}  // namespace diag
