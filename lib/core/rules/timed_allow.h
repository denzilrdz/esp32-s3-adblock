#pragma once
// Allow rules that end by themselves (dashboard "Allow for 1 hour", ARCHITECTURE.md §6.1).
// Each covers a name and its subdomains, like a permanent allow rule (rule_list.h).
//
//  - A rule ends by monotonic time, so a wall-clock step neither extends nor shortens it in
//    the run it was added in.
//  - Added while the clock is synced it survives a restart: the file holds the span of wall
//    time it may apply in, "<domain> <from> <until>\n" (Unix seconds). A loaded rule waits
//    ("pending") until the clock is synced, then runs for the rest of the span. Outside it,
//    also before `from` (a clock set back: nobody knows how much time has passed), it is
//    dropped.
//  - After a restart the saved end is all there is to trust: the clock may have been wrong
//    when the rule was restored. A step forward brings the end closer, and nothing ever
//    moves it later.
//  - Otherwise, when the wall clock steps, tick() moves the span along and asks for a save.
//  - Added before the clock is synced it lasts for this run only and never reaches the file.
//
// Edits are planned and saved before they are applied, as in rule_list.h. Between the two,
// tick() may run in another task. Not thread-safe: the owner (RuleStore)
// locks around every call and publishes the active rules to the matcher after a change; the
// DNS tasks never see this table.

#include <cstddef>
#include <cstdint>
#include <functional>

#include "hal/clock.h"
#include "rules/rule_domain.h"
#include "rules/rule_list.h"

namespace rules {

constexpr uint32_t kMinAllowSeconds = 60;
constexpr uint32_t kMaxAllowSeconds = 24 * 3600;

// Digits only, within the two limits.
bool parseAllowSeconds(const char* s, size_t len, uint32_t& out);

// One reading of both clocks.
struct AllowClock {
  uint64_t nowMs = 0;
  bool synced = false;
  int64_t unixNow = 0;  // only if synced
};
AllowClock readAllowClock(const hal::IClock& clock);

struct TimedAllowView {
  char domain[kMaxRuleDomain + 1] = {0};
  uint32_t secondsLeft = 0;  // rounded up; 0 while pending
  bool pending = false;      // from flash, waiting for the clock
};

class TimedAllowTable {
 public:
  static constexpr size_t kMax = 32;
  static constexpr size_t kMaxTextBytes = kMax * (kMaxRuleDomain + 1 + 20 + 1 + 20 + 1);

  struct Entry {
    char domain[kMaxRuleDomain + 1];
    uint8_t len;
    bool pending;
    bool restored;    // from the file: endsMs is only as good as the clock at that time
    uint64_t endsMs;  // unless pending
    int64_t from;     // the span in the file; until == 0: this run only
    int64_t until;
  };

  struct Edit {
    RuleStatus status = RuleStatus::kOk;
    bool save = false;  // the file changes: write serialize(&edit) before apply()
    bool adds = false;  // else removes
    Entry entry = {};
  };

  // `domain` is in normal form (rule_domain.h). The same name again restarts its time.
  Edit planAdd(const char* domain, size_t len, uint32_t seconds, const AllowClock& now) const;
  Edit planRemove(const char* domain, size_t len) const;
  // The file with the edit made (null: as it is now), whole lines; returns its length.
  size_t serialize(const Edit* edit, uint64_t nowMs, char* out, size_t cap) const;
  void apply(const Edit& edit, uint64_t nowMs);

  // Changes that no edit saved yet. Take changes() with serialize(), and pass it to
  // markSaved() once that text is on flash.
  uint32_t changes() const { return changes_; }
  void markSaved(uint32_t changes) { saved_ = changes; }
  bool unsaved() const { return changes_ != saved_; }

  // Replaces the table with the file's valid lines, all pending. Returns their number.
  size_t parse(const char* text, size_t len);

  struct Tick {
    uint8_t started = 0;  // the clock is synced: these apply now
    uint8_t ended = 0;
    uint8_t dropped = 0;                               // pending ones outside their span
    bool changed() const { return started || ended; }  // the active rules differ
  };
  // Every few seconds: how late a rule ends depends on it. Calls ended(domain, len) for each
  // rule that applied and is over, while it is still in the table.
  using Ended = std::function<void(const char* domain, size_t len)>;
  Tick tick(const AllowClock& now, const Ended& ended = {});

  // Whether `domain` (exactly) is a rule that applies. One that is over still does, with no
  // time left, until tick() removes it.
  bool active(const char* domain, size_t len, uint64_t nowMs, uint32_t& secondsLeft) const;
  template <typename Fn>  // fn(domain, len) for each of those
  void forEachActive(Fn fn) const {
    for (size_t i = 0; i < count_; i++)
      if (!entries_[i].pending) fn(entries_[i].domain, entries_[i].len);
  }
  // A permanent rule for the same name has taken over. False if there was no such rule.
  bool takeOver(const char* domain, size_t len);

  size_t list(TimedAllowView* out, size_t max, uint64_t nowMs) const;  // without those that are over
  size_t size() const { return count_; }

 private:
  static bool over(const Entry& e, uint64_t nowMs) { return !e.pending && nowMs >= e.endsMs; }
  int find(const char* domain, size_t len) const;
  void erase(size_t i);
  void drop(size_t i);  // erase(), and the file has to follow

  Entry entries_[kMax];
  size_t count_ = 0;
  uint32_t changes_ = 0;
  uint32_t saved_ = 0;
};

}  // namespace rules
