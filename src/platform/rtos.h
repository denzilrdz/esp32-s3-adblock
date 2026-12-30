#pragma once
// Small RAII wrappers over FreeRTOS primitives.

#include <freertos/FreeRTOS.h>
#include <freertos/semphr.h>

#include "hal/lock.h"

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

// A lock held for long work: a whole blocklist update or upload, minutes at a time. Not a
// mutex, on purpose. FreeRTOS gives a task that inherited a higher priority its own back
// only when it holds no mutex at all, so with a mutex held throughout, one brief wait of
// the Wi-Fi task for the flash left the web task (idle priority) at priority 23 until the
// upload ended (core dump, 2026-12). A binary semaphore neither inherits nor counts. Nobody
// may wait for it for long: use Mutex for short locks.
class LongLock {
 public:
  LongLock() : handle_(xSemaphoreCreateBinary()) { unlock(); }  // created taken
  ~LongLock() {
    if (handle_) vSemaphoreDelete(handle_);
  }
  LongLock(const LongLock&) = delete;
  LongLock& operator=(const LongLock&) = delete;

  bool valid() const { return handle_ != nullptr; }
  // Always false if the semaphore could not be created.
  bool tryLock(uint32_t waitMs = 0) {
    return handle_ && xSemaphoreTake(handle_, pdMS_TO_TICKS(waitMs)) == pdTRUE;
  }
  void unlock() {
    if (handle_) xSemaphoreGive(handle_);
  }

 private:
  SemaphoreHandle_t handle_;
};

// Mutex for core code (hal::ILock).
class HalLock final : public hal::ILock {
 public:
  bool ensure() { return m_.ensure(); }
  void lock() override { m_.lock(); }
  void unlock() override { m_.unlock(); }

 private:
  Mutex m_;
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
// update lock longer than the maintenance watchdog allows it to wait.
class TryLockGuard {
 public:
  explicit TryLockGuard(LongLock& m) : m_(m), locked_(m.tryLock()) {}
  ~TryLockGuard() {
    if (locked_) m_.unlock();
  }
  explicit operator bool() const { return locked_; }
  TryLockGuard(const TryLockGuard&) = delete;
  TryLockGuard& operator=(const TryLockGuard&) = delete;

 private:
  LongLock& m_;
  bool locked_;
};

}  // namespace platform
