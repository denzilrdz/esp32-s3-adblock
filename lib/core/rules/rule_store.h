#pragma once
// The two custom rule lists: their files (/custom.txt, /allow.txt), the lists in memory and
// the hashes that lookups use. A change is saved before it applies, and everything that can
// run out of memory comes before the save.
//
// The lists belong together: an allow rule is often the exception to a block rule. After a
// start that left them on flash (diag/hung_start.h) the first use brings back both or
// neither, whichever list it is for.
//
// Callers of everything but list() and problems() take turns (BlocklistManager::rulesLock_).

#include <atomic>

#include "blocklist/matcher.h"
#include "hal/file_system.h"
#include "hal/lock.h"
#include "hal/logger.h"
#include "rules/rule_list.h"
#include "util/safe_file.h"

namespace rules {

// Why rules that are stored don't apply.
struct RuleProblems {
  bool skipped = false;  // both lists are still on flash, no custom rule applies
  bool blockIncomplete = false, allowIncomplete = false;  // not read to the end; the rest applies
  bool any() const { return skipped || blockIncomplete || allowIncomplete; }
};

class RuleStore {
 public:
  static constexpr size_t kMaxRules = 1000;  // per list

  // `memory` holds the lists and hashes. `listsLock` is only taken to swap or copy pointers.
  RuleStore(hal::IFileSystem& fs, util::Pacing pacing, util::Memory memory, blocklist::Matcher& matcher,
            hal::ILock& listsLock, hal::ILogger& log);

  // Boot. Without `load` the rules stay on flash, unused.
  void begin(bool load);

  // Rules in normal form. kOk: saved and applied, or nothing to do. Anything else: both lists
  // are as before, in memory and on flash (a skipped start may have been made up for).
  RuleStatus add(bool allow, Rule r);
  RuleStatus remove(bool allow, Rule r);
  RuleStatus replace(bool allow, const RuleListPtr& next);  // whole list, also over an unreadable file

  // Reads again what is missing. kOk: all rules apply. kNoMemory: nothing changed.
  // kNotLoaded: a file is damaged; what could be read applies.
  RuleStatus reload();

  RuleListPtr list(bool allow) const;  // what applies; never null
  RuleListPtr complete(bool allow);    // null if the file can't be read, or no memory
  RuleProblems problems() const;

 private:
  struct Sets {
    blocklist::DomainSet block, allow;
  };
  util::SafeFile& file(bool allow) { return allow ? allowFile_ : blockFile_; }
  RuleStatus ready(bool allow);
  RuleStatus retry(bool allow);
  // `next`: what could be read, also after an error.
  RuleStatus read(bool allow, RuleListPtr& next);
  RuleStatus save(bool allow, const RuleListPtr& next, util::SaveMode mode);
  bool buildSets(const RuleList& block, const RuleList& allow, Sets& out) const;
  void apply(RuleListPtr block, RuleListPtr allow, Sets sets);
  void noteProblems();

  util::Memory memory_;
  blocklist::Matcher& matcher_;
  hal::ILock& listsLock_;
  hal::ILogger& log_;
  util::SafeFile blockFile_, allowFile_;
  bool skipped_ = false;
  std::atomic<uint8_t> problems_{0};
  RuleListPtr block_, allow_;  // written under listsLock_
};

}  // namespace rules
