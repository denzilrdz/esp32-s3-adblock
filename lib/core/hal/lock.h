#pragma once
// A mutual-exclusion lock for core code that several tasks share. On the device it is a
// FreeRTOS mutex with priority inheritance (platform::HalLock), in tests a std::mutex.

namespace hal {

class ILock {
 public:
  virtual ~ILock() = default;
  virtual void lock() = 0;
  virtual void unlock() = 0;
};

}  // namespace hal
