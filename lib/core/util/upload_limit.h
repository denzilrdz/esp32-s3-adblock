#pragma once
// One total time limit for an upload that arrives inside a single library call.
//
// The web server hands over an upload in pieces of 1.4 KB, so a limit that is only checked there
// is no limit: a client that sends a byte every few seconds needs hours for one piece. So a second
// task calls watch(), which ends the reading (shutdown() of the socket) when the time is up.
//
// The lock keeps the descriptor valid during that: the web task calls stop() before anything
// closes the socket, and the number could belong to another connection afterwards.

#include <cstdint>

#include "hal/clock.h"
#include "hal/lock.h"

namespace util {

class UploadLimit {
 public:
  UploadLimit(const hal::IClock& clock, hal::ILock& lock, uint32_t budgetMs)
      : clock_(clock), lock_(lock), budgetMs_(budgetMs) {}

  // --- the task that owns the socket ---
  // Further calls change nothing until stop(), so several files in one request can't extend it.
  void start(int fd) {
    Guard g(lock_);
    if (fd_ >= 0) return;
    fd_ = fd;
    sinceMs_ = clock_.monotonicMs();
    spentMs_ = 0;
    paused_ = cut_ = false;
  }
  // Around our own work on a file that has arrived (checking, installing): not the client's time.
  void pause() {
    Guard g(lock_);
    if (fd_ < 0 || paused_) return;
    spentMs_ = spent();
    paused_ = true;
  }
  void resume() {
    Guard g(lock_);
    if (fd_ < 0 || !paused_) return;
    sinceMs_ = clock_.monotonicMs();
    paused_ = false;
  }
  void stop() {
    Guard g(lock_);
    fd_ = -1;
    cut_ = false;
  }
  // The time is up. Stays true until stop().
  bool over() const {
    Guard g(lock_);
    return expired();
  }

  // --- the other task, every few seconds ---
  // Calls cut(fd) once when the time is up. It must not wait for the network.
  template <typename Cut>
  void watch(Cut cut) {
    Guard g(lock_);
    if (cut_ || !expired()) return;
    cut_ = true;
    cut(fd_);
  }

 private:
  struct Guard {
    explicit Guard(hal::ILock& l) : lock(l) { lock.lock(); }
    ~Guard() { lock.unlock(); }
    hal::ILock& lock;
  };
  uint64_t spent() const { return spentMs_ + (paused_ ? 0 : clock_.monotonicMs() - sinceMs_); }
  bool expired() const { return fd_ >= 0 && (cut_ || (!paused_ && spent() > budgetMs_)); }

  const hal::IClock& clock_;
  hal::ILock& lock_;
  const uint32_t budgetMs_;
  uint64_t sinceMs_ = 0, spentMs_ = 0;
  int fd_ = -1;  // -1: no upload
  bool paused_ = false, cut_ = false;
};

}  // namespace util
