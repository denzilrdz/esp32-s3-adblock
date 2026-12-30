#pragma once
// Small RAII wrappers over FreeRTOS primitives.

#include <freertos/FreeRTOS.h>
#include <freertos/semphr.h>

namespace platform {

class Mutex {
 public:
  Mutex() : handle_(xSemaphoreCreateMutex()) {}
  ~Mutex() {
    if (handle_) vSemaphoreDelete(handle_);
  }
  Mutex(const Mutex&) = delete;
  Mutex& operator=(const Mutex&) = delete;

  // Retry an allocation that failed at construction, before publishing the owner.
  bool ensure() {
    if (!handle_) handle_ = xSemaphoreCreateMutex();
    return handle_ != nullptr;
  }

  void lock() { xSemaphoreTake(handle_, portMAX_DELAY); }
  bool tryLock(uint32_t waitMs = 0) { return xSemaphoreTake(handle_, pdMS_TO_TICKS(waitMs)) == pdTRUE; }
  void unlock() { xSemaphoreGive(handle_); }

 private:
  SemaphoreHandle_t handle_;
};

class LockGuard {
 public:
  explicit LockGuard(Mutex& m) : m_(m) { m_.lock(); }
  ~LockGuard() { m_.unlock(); }
  LockGuard(const LockGuard&) = delete;
  LockGuard& operator=(const LockGuard&) = delete;

 private:
  Mutex& m_;
};

// Non-blocking acquisition for the maintenance task: an upload can hold the
// update mutex longer than the maintenance watchdog allows it to wait.
class TryLockGuard {
 public:
  explicit TryLockGuard(Mutex& m) : m_(m), locked_(m.tryLock()) {}
  ~TryLockGuard() {
    if (locked_) m_.unlock();
  }
  explicit operator bool() const { return locked_; }
  TryLockGuard(const TryLockGuard&) = delete;
  TryLockGuard& operator=(const TryLockGuard&) = delete;

 private:
  Mutex& m_;
  bool locked_;
};

}  // namespace platform
