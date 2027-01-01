#pragma once
// A mutex held across several calls, where no scope can own a guard: an upload arrives as
// separate callbacks (start, data, end or aborted). release() may be called on every way
// out, also twice or without the lock, and acquire() lets go of a hold somebody forgot,
// so one lost callback can't lock everyone out for good.
//
// One task owns the object. Lockable needs tryLock(waitMs) and unlock().

#include <cstdint>

namespace util {

template <typename Lockable>
class HeldLock {
 public:
  explicit HeldLock(Lockable& m) : m_(m) {}
  ~HeldLock() { release(); }
  HeldLock(const HeldLock&) = delete;
  HeldLock& operator=(const HeldLock&) = delete;

  bool acquire(uint32_t waitMs) {
    release();
    held_ = m_.tryLock(waitMs);
    return held_;
  }
  bool held() const { return held_; }
  void release() {
    if (held_) m_.unlock();
    held_ = false;
  }

 private:
  Lockable& m_;
  bool held_ = false;
};

}  // namespace util
