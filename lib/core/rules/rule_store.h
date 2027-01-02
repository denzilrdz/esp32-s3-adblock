#pragma once
// The custom rules: two lists (/custom.txt, /allow.txt), the allow rules with an end
// (/allow_until.txt, timed_allow.h) and the hashes that lookups use. A change is saved before
// it applies, and everything that can run out of memory comes before the save.
//
// A timed rule also starts and ends by itself, in tickTimed(), at any moment of an edit in
// another task. So an edit only makes room for the hashes before its save (reserve()) and
// fills them in when it applies (take()): that needs no memory. Nor does an end, which takes
// one hash out of the published set. Only a restored rule that starts needs a new set; without
// memory the old one stays (`stale`), the name stays blocked, and the next tick tries again.
//
// The lists belong together: an allow rule is often the exception to a block rule. After a
// start that left them on flash (diag/hung_start.h) the first use brings back all or
// nothing, whichever list it is for. That goes for the timed rules too: until then they are
// off, and their time goes on.
//
// Callers take turns (BlocklistManager::rulesLock_), but for list(), timedAllows(), explain(),
// problems() and tickTimed(), which never wait for flash.

#include <atomic>

#include "blocklist/matcher.h"
#include "diag/why.h"
#include "hal/clock.h"
#include "hal/file_system.h"
#include "hal/lock.h"
#include "hal/logger.h"
#include "rules/rule_list.h"
#include "rules/timed_allow.h"
#include "util/safe_file.h"

namespace rules {

// Why rules that are stored don't apply.
struct RuleProblems {
  bool skipped = false;  // all are still on flash, no custom rule applies
  // Not read to the end; the rest applies.
  bool blockIncomplete = false, allowIncomplete = false, timedIncomplete = false;
  bool stale = false;  // a timed rule can't start: no memory, tickTimed() tries again
  bool any() const { return skipped || blockIncomplete || allowIncomplete || timedIncomplete || stale; }
};

// What the owner can't have seen when they allow `domain` (any form) themselves: that it goes over a
// block rule which was off after a failed start (`before` the rule was added), or may go over one that
// can't be read. "" if there is nothing to say.
void warnGoesOver(const RuleProblems& before, const RuleProblems& now, const RuleList& blocks,
                  const char* domain, char* out, size_t cap);

class RuleStore {
 public:
  static constexpr size_t kMaxRules = 1000;  // per list

  // `memory` holds the lists, hashes and timed rules. `listsLock` is never held across file
  // access, logging or a lookup, at most while the hashes are made (watched tasks take it).
  RuleStore(hal::IFileSystem& fs, util::Pacing pacing, util::Memory memory, blocklist::Matcher& matcher,
            hal::ILock& listsLock, hal::ILogger& log, const hal::IClock& clock);
  ~RuleStore();
  RuleStore(const RuleStore&) = delete;
  RuleStore& operator=(const RuleStore&) = delete;

  // Boot. Without `load` the rules stay on flash, unused.
  void begin(bool load);

  // Rules in normal form. kOk: saved and applied, or nothing to do. Anything else: both lists
  // are as before, in memory and on flash (a skipped start may have been made up for).
  RuleStatus add(bool allow, Rule r);
  RuleStatus remove(bool allow, Rule r);
  RuleStatus replace(bool allow, const RuleListPtr& next);  // whole list, also over an unreadable file
  // Both whole lists, without reading the old ones: they may not fit in memory. Memory is
  // checked before anything is saved. If only `block` could be saved, the old allow rules stay
  // on flash and apply with it, or no rule does (`skipped`) if they can't be loaded.
  void replaceBoth(const RuleListPtr& block, const RuleListPtr& allow, RuleStatus& blockStatus,
                   RuleStatus& allowStatus);
  // An allow rule for `seconds`. The same name in the allow list wins: kOk, nothing changes.
  // remove(true, ...) takes either kind. `thisRunOnly`: no clock yet, so a restart ends it.
  RuleStatus addTimed(Rule r, uint32_t seconds, bool& thisRunOnly);

  // Reads again what is missing. kOk: all rules apply. kNoMemory: nothing changed.
  // kNotLoaded, kTimedNotLoaded: a file is damaged; what could be read applies.
  // With `gaveUp`, the user's "Try again": a damaged file of timed rules that fails here once
  // more is replaced by what could be read of it, now or before (then *gaveUp is true), as it
  // would block these rules forever and they last a day at most. The two lists are never
  // given up.
  RuleStatus reload(bool* gaveUp = nullptr);

  RuleListPtr list(bool allow) const;  // what applies; never null
  // Null if the file can't be read (`why`: kNotLoaded) or no memory (kNoMemory).
  RuleListPtr complete(bool allow, RuleStatus* why = nullptr);
  RuleProblems problems() const;

  // Starts and ends timed rules, in memory only: how late depends on how often this runs.
  void tickTimed();
  void saveTimedChanges();  // the file follows; after a failure at most once a minute
  bool timedAllows(util::Block<TimedAllowView>& out) const;  // false: no memory
  // What a lookup says now and which rule it was (GET /api/why).
  diag::WhyMatch explain(const char* name, size_t len, blocklist::MatchTrace& trace) const;

 private:
  struct Sets {
    blocklist::DomainSet block, allow;
    blocklist::PatternSet blockPatterns, allowPatterns;
  };
  struct TimedText {
    char* data = nullptr;
    size_t len = 0;
  };
  util::SafeFile& file(bool allow) { return allow ? allowFile_ : blockFile_; }
  RuleStatus ready(bool allow);
  RuleStatus retry(bool allow);
  // `next`: what could be read, also after an error.
  RuleStatus read(bool allow, RuleListPtr& next);
  RuleStatus save(bool allow, const RuleListPtr& next, util::SaveMode mode);
  RuleStatus write(bool allow, const RuleList& next, util::SaveMode mode);
  RuleStatus noMemory(const char* doing);
  RuleStatus readTimed(TimedText& text);
  RuleStatus retryTimed();
  bool removeTimed(Rule r, RuleStatus& result);  // false: there is none
  RuleStatus commitTimed(const TimedAllowTable::Edit& edit);
  // Null: as they are now.
  RuleStatus writeTimed(const TimedAllowTable::Edit* edit, util::SaveMode mode = util::SaveMode::kEdit);
  bool makeTable();
  void release(TimedText& text);

  // Room for the hashes of these lists and of a full table of timed rules. False: no memory.
  bool reserve(const RuleList& block, const RuleList& allow, Sets& out) const;
  // Takes the lists into use, with the timed rules in `timed` instead of those in the table and
  // with `edit` made (both may be null). `sets`: reserved for these lists. Can't fail.
  void take(RuleListPtr block, RuleListPtr allow, const TimedText* timed, const TimedAllowTable::Edit* edit,
            Sets sets);
  bool install(RuleListPtr block, RuleListPtr allow, const TimedText* timed);  // both; false: no memory
  void logTick(const TimedAllowTable::Tick& t);

  // The caller holds listsLock_ for these.
  void publish(Sets& sets);  // fills them first
  void republish();
  TimedAllowTable::Tick tickLocked(const AllowClock& now);
  void dropReplaced();
  void noteProblems();

  util::Memory memory_;
  blocklist::Matcher& matcher_;
  hal::ILock& listsLock_;
  hal::ILogger& log_;
  const hal::IClock& clock_;
  util::SafeFile blockFile_, allowFile_, timedFile_;
  bool skipped_ = false;
  std::atomic<uint8_t> problems_{0};
  std::atomic<bool> stale_{false};
  bool staleLogged_ = false;  // tickTimed() only
  uint64_t timedRetryAtMs_ = 0;
  // Written under listsLock_.
  RuleListPtr block_, allow_;
  size_t timedRead_ = 0;              // bytes of the timed file that went into timed_
  TimedAllowTable* timed_ = nullptr;  // from memory_ once it is needed (9 KB)
  uint32_t setsRevision_ = 0;         // counts what the matcher got
};

}  // namespace rules
