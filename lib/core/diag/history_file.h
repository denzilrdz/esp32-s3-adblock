#pragma once
// The totals on flash: the hours at most once an hour, and once before a planned restart. Without
// new lookups nothing is written. After a power cut or a crash up to an hour of counts is missing.
// The finished days have a file of their own, written with the hours when one has changed: about
// once a day. After the hours, never before them: whatever is cut short, the days of the last week
// can be added up again.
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
  static constexpr uint8_t kMaxDayReads = 24;  // one each time the hours are saved

  // `buf`: History::kFileBytes, used while loading and saving.
  HistoryFile(History& history, hal::IFileSystem& fs, const hal::IClock& clock, util::Pacing pacing,
              uint8_t* buf)
      : history_(history),
        clock_(clock),
        file_(fs, "/history.bin", pacing),
        days_(fs, "/days.bin", pacing),
        buf_(buf) {}

  enum class Load { kLoaded, kMissing, kDropped /* unreadable, damaged or of another version */ };
  // Boot, before the first query. kDropped: one of the two was, the other is used. Days that could
  // not be read (not: damaged ones) are tried again before each save.
  Load load();

  enum class Save { kNothing, kSaved, kFailed };
  Save tick();     // saves if an hour has passed since the last try
  Save saveNow();  // before a planned restart

 private:
  static constexpr size_t kTooLong = SIZE_MAX;
  util::LoadResult read(util::SafeFile& file, size_t& len);
  bool loadDays();

  History& history_;
  const hal::IClock& clock_;
  util::SafeFile file_;
  util::SafeFile days_;
  util::SaveMode daysMode_ = util::SaveMode::kEdit;
  uint8_t dayReads_ = 0;  // that failed since the start, without the one at boot
  uint8_t* buf_;
  uint32_t saved_ = 0;      // History::recorded() at the last save
  uint32_t savedDays_ = 0;  // History::dayChanges() at the last save
  uint64_t triedMs_ = 0;    // boot counts as a try: restarts in a row don't add writes
};

}  // namespace diag
