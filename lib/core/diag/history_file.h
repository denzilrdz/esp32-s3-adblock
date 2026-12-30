#pragma once
// The hourly totals on flash: at most one write an hour, and one before a planned restart.
// Without new lookups nothing is written. After a power cut or a crash up to an hour of
// counts is missing.
//
// Not thread-safe, and save() sleeps between writes: the owner holds a lock that no DNS task
// takes (util::SafeFile).

#include "diag/history.h"
#include "hal/file_system.h"
#include "util/safe_file.h"

namespace diag {

class HistoryFile {
 public:
  static constexpr uint32_t kEveryMs = 3600 * 1000;

  // `buf`: History::kFileBytes, used while loading and saving.
  HistoryFile(History& history, hal::IFileSystem& fs, const hal::IClock& clock, util::Pacing pacing,
              uint8_t* buf)
      : history_(history), clock_(clock), file_(fs, "/history.bin", pacing), buf_(buf) {}

  enum class Load { kLoaded, kMissing, kDropped /* unreadable, damaged or of another version */ };
  Load load();  // boot, before the first query

  enum class Save { kNothing, kSaved, kFailed };
  Save tick();     // saves if an hour has passed since the last try
  Save saveNow();  // before a planned restart

 private:
  History& history_;
  const hal::IClock& clock_;
  util::SafeFile file_;
  uint8_t* buf_;
  uint32_t saved_ = 0;    // History::recorded() at the last save
  uint64_t triedMs_ = 0;  // boot counts as a try: restarts in a row don't add writes
};

}  // namespace diag
