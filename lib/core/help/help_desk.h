#pragma once
// The help page for people without the dashboard password (ARCHITECTURE.md §5.12): who has paused
// the block list for their own device, and which sites the owner is asked to unblock.
//
// Everything here can be driven by any host in the network, so all of it has a fixed size and
// stays in RAM: a restart forgets it, and nobody can cause a write to flash. A full table refuses
// and never drops a request that waits or a count that still runs. Half of each table is for
// devices that the owner knows (a name or a profile), so that one host with many addresses can't
// keep those out. It can keep out the others.
//
// Only pause(), ask() and what the owner does change anything: any website can make a browser
// load the state of the page.
//
// Thread-safe. The DNS tasks take the lock only while some device is paused.

#include <atomic>
#include <cstddef>
#include <cstdint>

#include "clients/device_list.h"
#include "hal/clock.h"
#include "hal/lock.h"
#include "rules/rule_domain.h"

namespace help {

// A device that uses the page, by the address its connection comes from.
struct Visitor {
  clients::DeviceKey key;
  bool known = false;  // to the owner
};

enum class PauseResult : uint8_t { kOk, kUsedUp, kBusy };
enum class AskResult : uint8_t { kOk, kWaiting, kTooOften, kFull };  // kWaiting: too many do already
enum class Answer : uint8_t { kNone, kHour, kAlways, kNo, kDone };   // kNone: waits
const char* answerName(Answer a);                                    // "waiting", "hour", ...
bool parseAnswer(const char* s, Answer& out);                        // one that the owner can give

struct Request {
  uint32_t id = 0;
  char name[rules::kMaxRuleDomain + 1] = {0};
  Visitor from;
  Answer answer = Answer::kNone;
  uint32_t agoS = 0;   // since it was asked
  uint32_t leftS = 0;  // kHour: of the hour
};

class HelpDesk {
 public:
  static constexpr uint32_t kPauseMs = 5 * 60 * 1000;
  static constexpr uint32_t kHourMs = 3600 * 1000;
  // Then an open request is forgotten; that of an unknown device sooner, as it holds a place
  // that others need.
  static constexpr uint32_t kWaitMs = 24 * kHourMs, kUnknownWaitMs = 2 * kHourMs;
  static constexpr size_t kPausesPerHour = 4, kAsksPerHour = 5, kWaitingPerDevice = 2;
  static constexpr size_t kMaxRequests = 16, kMaxVisitors = 32;  // half for known devices

  HelpDesk(const hal::IClock& clock, hal::ILock& lock) : clock_(clock), lock_(lock) {}

  void setOn(bool on);  // off: also forgets everything
  bool isOn() const { return on_; }

  // ---- DNS tasks. For every query only the first; the second is part of listPaused()
  // (help/list_pause.h), which also asks whether the device may.
  bool anyPaused() const { return pausedCount_.load(std::memory_order_relaxed) != 0; }
  // Seconds left, 0: not paused. A pause belongs to the device, by its MAC if that is known: it
  // goes along to a new address, and not to another device that gets the old one.
  uint32_t pausedFor(const clients::DeviceKey& k);

  // ---- The page. All of it does nothing while it is off.
  // kOk also if it is paused already, and then nothing changes. `waitS`: kUsedUp for so long.
  PauseResult pause(const Visitor& v, uint32_t& waitS) { return tryPause(v, waitS, true); }
  PauseResult canPause(const Visitor& v, uint32_t& waitS) { return tryPause(v, waitS, false); }
  bool endPause(const Visitor& v);  // false: there was none

  // `browser`: the key of the one that asks. `name` in normal form. The same again: kOk.
  AskResult ask(const Visitor& v, uint64_t browser, const char* name, uint32_t& waitS);
  // The requests that this browser made, newest first. Not by address: several people can share one.
  static constexpr size_t kShown = kAsksPerHour;
  size_t requestsOf(uint64_t browser, Request (&out)[kShown]);

  // ---- The owner
  size_t waiting();
  // In the order they came, so that a new one moves none of the others: start with `after` 0.
  bool next(uint32_t& after, Request& out);
  bool find(uint32_t id, Request& out);
  bool answer(uint32_t id, Answer a);  // false: gone, or answered already
  // The requests: all, or those of unknown devices. Also what unknown devices have used up, as they can
  // hold every place that others like them could get. A pause that runs goes on.
  void clear(bool onlyUnknown);
  // Everybody with a request or a count, one at a time, and what the owner knows about them by now.
  bool nextVisitor(size_t& cursor, Visitor& out);
  void setKnown(const clients::DeviceKey& k, bool known);
  bool nextPaused(size_t& cursor, clients::DeviceKey& who, uint32_t& leftS);

 private:
  template <size_t N>
  struct Use {  // one device; free once all times and the pause are over
    Visitor who;
    uint64_t times[N] = {0};  // when each use stops counting
    uint64_t pausedUntil = 0;
  };
  template <size_t N>
  using Uses = Use<N>[kMaxVisitors];
  struct Entry {
    uint32_t id = 0;  // 0: free
    Visitor who;
    uint64_t browser = 0;
    uint64_t askedMs = 0, answeredMs = 0;
    Answer answer = Answer::kNone;
    char name[rules::kMaxRuleDomain + 1] = {0};
  };

  PauseResult tryPause(const Visitor& v, uint32_t& waitS, bool doIt);
  // The caller holds lock_ for these.
  template <size_t N>
  static uint32_t waitFor(const Uses<N>& uses, const Visitor& v, uint64_t now);
  template <size_t N>
  static Use<N>* placeFor(Uses<N>& uses, const Visitor& v, uint64_t now);
  template <size_t N>
  static void count(Uses<N>& uses, Use<N>& own, const Visitor& v, uint64_t now);
  template <size_t N>
  static void forgetUnknown(Uses<N>& uses, uint64_t now);
  Entry* freeEntry(const Visitor& v);
  void forgetOld(uint64_t now);
  void countPaused(uint64_t now);
  void fill(const Entry& e, uint64_t now, Request& out) const;

  const hal::IClock& clock_;
  hal::ILock& lock_;
  std::atomic<bool> on_{false};
  std::atomic<uint32_t> pausedCount_{0};  // one that is over counts until somebody looks
  // lock_:
  uint32_t lastId_ = 0;
  Uses<kPausesPerHour> pauses_;  // apart, so that asking can't use up the places for pausing
  Uses<kAsksPerHour> asks_;
  Entry entries_[kMaxRequests];
};

}  // namespace help
