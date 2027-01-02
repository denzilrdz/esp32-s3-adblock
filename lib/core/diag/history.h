#pragma once
// The counters behind the dashboard's charts (GET /api/history, ARCHITECTURE.md §4.5):
//   - totals per local clock hour for the last 8 days: numbers only, in every privacy level;
//   - totals of each finished local day for the last 30: the same, added up from the hours;
//   - today's lists: lookups per device and the most blocked names. They follow the query
//     log's level.
//
// Written from the DNS tasks: record() never allocates, logs, reads the wall clock or touches
// flash, and does bounded work under one short lock. The lock is a leaf: nothing else is
// locked inside it. When the running hour and the day end is worked out beforehand by tick()
// (maintenance task), so an hour changes on time even while that task is busy for minutes.
//
// Clock. Hours are found by the unix time of their start, never by position:
//   - Before the first sync they are counted by uptime, and moved to the clock hour that holds
//     their middle once the clock is set. If that takes over an hour, they can be up to half
//     an hour off.
//   - After a step of the clock, counting goes on in the hour that is right now, a new one or
//     one that exists. Nothing is deleted then, because the new time may be the wrong one.
//     Hours a wrong clock made fall outside the 8 days that are shown, or stay where they
//     were counted.
//   - An hour that begins because time passed starts from zero. What is there already was
//     counted while the clock was ahead. Only a clock put back by a few seconds may enter the
//     same hour twice. The price: a clock that is wrongly behind for hours erases the real
//     hours it goes through, one as each of them begins.
//   - Today's lists start again if they reach back to before today's midnight.
//   - Days are added up from the hours that are kept, by tick(): when a day has ended, when the clock
//     is first known, and when midnight is another moment than before (a clock step, a new time
//     zone). So a day that ended while the board was off is there too, and the days that the hours
//     reach follow a new zone; older ones stay as they were counted. Adding up again only replaces
//     a day if none of its hours has been lost since.

#include <cstddef>
#include <cstdint>

#include "diag/query_log.h"
#include "diag/top_names.h"
#include "hal/clock.h"
#include "hal/lock.h"

namespace diag {

struct HourTotals {
  uint32_t n = 0;                      // all lookups
  uint32_t b = 0;                      // blocked by a rule or the list (a banned client's lookups are not)
  uint32_t m = 0;                      // from the cache
  uint32_t f = 0;                      // answered by an upstream
  uint64_t bUs = 0, mUs = 0, fUs = 0;  // summed answer times of b, m, f, microseconds
};

// A finished local day. 16 bytes, here and on flash.
struct DayTotals {
  uint16_t date;   // days since 1 January 1970, by the local calendar; 0 = not used
  uint8_t hours;   // clock hours with the board on at any time in them (a gap of almost 2 h can hide)
  uint8_t of;      // clock hours the day had (23 to 25); more than `hours`: only partly known
  uint32_t start;  // unix time of its midnight, tells a day of another time zone
  uint32_t n, b;   // as in HourTotals
};

struct HistorySnapshot;

class History {
 public:
  static constexpr size_t kHours = 192;    // shown: 8 days
  static constexpr size_t kSlots = 208;    // kept: some room for hours of a wrong clock
  static constexpr size_t kDays = 30;      // shown: finished days, so 31 with today
  static constexpr size_t kDaySlots = 40;  // kept: some room for days of a wrong clock
  static constexpr size_t kDevices = 96;   // counted at once, as many as the client table
  static constexpr size_t kDevicesShown = 32;
  static constexpr size_t kTopShown = 10;

  static size_t bytes();

  // `mem` (bytes(), aligned for uint64_t) must outlive the object. If it is null nothing is
  // counted and `lock` is never touched. `seed` should differ from boot to boot.
  History(void* mem, hal::ILock& lock, const hal::IClock& clock, QueryLogLevel level, uint32_t seed);
  History(const History&) = delete;
  History& operator=(const History&) = delete;

  bool available() const { return t_ != nullptr; }

  // Any task, one call per finished query. `name` is lowercase already (dns::Query). The
  // device's own lookups (127.0.0.0/8) are skipped, as in the query log.
  // A name that only a bedtime blocked (QueryReason::kClosed) isn't one of the most blocked: a phone
  // without internet asks for all of its names again and again.
  void record(uint32_t clientIpv4, const char* name, size_t nameLen, QueryOutcome outcome, uint32_t us,
              QueryReason reason = QueryReason::kNone);

  // Applies at once. Any change starts today's lists again, so that `since` is true for both.
  // Not from the DNS tasks: the old names are overwritten, in short pieces.
  void setLevel(QueryLogLevel level);
  void clearLists();  // hours and days stay
  // A device has another address, or an address another device: what today's lists counted for
  // `from` is counted for `to`. Any task, also the DNS tasks: one short lock, no allocation.
  void addressChanged(uint32_t from, uint32_t to);

  void tick();  // maintenance task, every few seconds

  // The hours as a file: numbers only. Version, count and CRC-32 are checked by restore().
  static constexpr size_t kHeaderBytes = 16, kHourBytes = 38;
  static constexpr size_t kFileBytes = kHeaderBytes + kSlots * kHourBytes;  // two flash blocks
  size_t save(uint8_t* out) const;  // kFileBytes; returns the length, 0 = no hours yet
  // Boot only, before the first record(). False: not such a file, nothing changed.
  bool restore(const uint8_t* data, size_t len);
  uint32_t recorded() const;  // counts record() calls: anything new to save?
  bool clocked() const;       // the running hour is known, hours can be saved

  // The days, in a file of their own: version 1.0.0 drops a file of hours with anything else in it.
  static constexpr size_t kDayFileBytes = kHeaderBytes + kDaySlots * sizeof(DayTotals);
  size_t saveDays(uint8_t* out) const;  // kDayFileBytes; returns the length
  // As restore(), but at any time (maintenance or web task): a day that is there stays if it knows more.
  bool restoreDays(const uint8_t* data, size_t len);
  uint32_t dayChanges() const;  // anything new to save?

  // Web task. Copies one entry per lock. False if nothing is available.
  bool snapshot(HistorySnapshot& out) const;
  // Web task: everything since local midnight, in `out`. False while the clock isn't set.
  bool today(HourTotals& out) const;

 private:
  struct Tables;

  void startUptimeHours();
  size_t find(uint32_t start) const;
  void countIn(uint32_t start, bool begins);
  void rollIfDue(uint64_t nowMs);
  void restartLists(uint64_t fromMs);
  void countDevice(uint32_t ip, bool blocked);
  void placeEarlyHours(int64_t now, uint64_t nowMs);
  void wipeNames();
  uint32_t hourStart(int64_t at) const;
  uint32_t dayStart(int64_t at) const;
  uint16_t dateOf(int64_t at) const;
  void addUpDays(int64_t now, uint32_t midnight);
  void keepDay(const DayTotals& d, bool allKept, uint16_t today);

  Tables* t_;
  hal::ILock& lock_;
  const hal::IClock& clock_;
  QueryLogLevel level_;
  TopNames names_;
  uint32_t recorded_ = 0;
  uint32_t changes_ = 0;      // of what is where: a reader starts again
  size_t run_ = 0;            // slot of the running hour
  size_t next_ = 0;           // slot for the next new hour (the oldest one)
  uint64_t hourEndMs_ = 0;    // when the running hour ends (monotonic) ...
  uint32_t nextStart_ = 0;    // ... and the start of the hour after it
  uint32_t again_ = 0;        // an hour that may begin twice: the clock was put back a little
  bool dayEnds_ = false;      // with it a day ends too
  bool clocked_ = false;      // false: hours are counted by uptime
  bool early_ = true;         // there may be hours counted by uptime
  uint64_t clockedMs_ = 0;    // when the clock was first known
  uint64_t listsFromMs_ = 0;  // today's lists count from here
  bool wholeDay_ = false;     // ... which was a midnight
  uint32_t midnight_ = 0;     // the start of today
  bool dayBegan_ = false;     // today began because time passed
  uint32_t daysFor_ = 0;      // the midnight up to which the days were added up (tick() only)
  uint32_t dayChanges_ = 0;   // of the finished days
  bool wipe_ = false;         // names of a day that ended are still in memory
};

struct HistorySnapshot {
  struct Hour {
    uint32_t start;
    HourTotals t;
  };
  struct Device {
    uint32_t ip, n, b;
  };
  uint32_t now;    // unix seconds, 0 = clock not set
  uint32_t since;  // today's lists count from here, 0 = clock not set
  QueryLogLevel level;
  size_t hours, days, devices, top;
  Hour hour[History::kSlots];                // oldest first, at most kHours of them
  DayTotals day[History::kDaySlots];         // oldest first, without today, at most kDays of them
  Device device[History::kDevices];          // most lookups first, at most kDevicesShown of them
  TopNames::Entry name[History::kTopShown];  // most blocked first
};

}  // namespace diag
