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

// A lock held for long work: a whole blocklist update or upload (minutes), or the save of a
// small file (up to seconds). Not a mutex, on purpose. FreeRTOS gives a task that inherited
// a higher priority its own back only when it holds no mutex at all, so with a mutex held
// throughout, one brief wait of the Wi-Fi task for the flash left the web task (idle
// priority) at priority 23 until the upload ended (core dump, 2026-12). A binary semaphore
// neither inherits nor counts. Without inheritance a waiter can wait long: watched tasks and
// the DNS tasks only try it (TryLockGuard); LongLockGuard is for the web task and setup().
// Use Mutex for short locks.
class LongLock {
 public:
  LongLock() : handle_(xSemaphoreCreateBinary()) { unlock(); }  // created taken
  ~LongLock() {
    if (handle_) vSemaphoreDelete(handle_);
  }
  LongLock(const LongLock&) = delete;
  LongLock& operator=(const LongLock&) = delete;

  bool valid() const { return handle_ != nullptr; }
  // Asserts if the semaphore could not be created: check valid() first where that matters.
  void lock() { xSemaphoreTake(handle_, portMAX_DELAY); }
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

// LongLock for core code.
class HalLongLock final : public hal::ITryLock {
 public:
  bool valid() const { return l_.valid(); }
  bool tryLock(uint32_t waitMs) override { return l_.tryLock(waitMs); }
  void unlock() override { l_.unlock(); }

 private:
  LongLock l_;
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

// Waits as long as it takes: never in a watched task or a DNS task (see LongLock).
class LongLockGuard {
 public:
  explicit LongLockGuard(LongLock& m) : m_(m) { m_.lock(); }
  ~LongLockGuard() { m_.unlock(); }
  LongLockGuard(const LongLockGuard&) = delete;
  LongLockGuard& operator=(const LongLockGuard&) = delete;

 private:
  LongLock& m_;
};

// Non-blocking acquisition for the maintenance task: an upload can hold the update lock,
// and a save its file's lock, longer than its watchdog allows it to wait.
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
