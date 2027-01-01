#pragma once
// A mutual-exclusion lock for core code that several tasks share. On the device it is a
// FreeRTOS mutex with priority inheritance (platform::HalLock), in tests a std::mutex.

#include <cstdint>

namespace hal {

class ILock {
 public:
  virtual ~ILock() = default;
  virtual void lock() = 0;
  virtual void unlock() = 0;
};

// For long work such as saving a file. Nobody waits longer than they say.
class ITryLock {
 public:
  virtual ~ITryLock() = default;
  virtual bool tryLock(uint32_t waitMs) = 0;
  virtual void unlock() = 0;
};

}  // namespace hal
