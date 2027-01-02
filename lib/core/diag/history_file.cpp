#include "diag/history_file.h"

#include <cstring>

namespace diag {

util::LoadResult HistoryFile::read(util::SafeFile& file, size_t& len) {
  len = 0;
  return file.load([&](const char* piece, size_t n) {
    if (n > History::kFileBytes - len) return false;  // not a file of ours
    memcpy(buf_ + len, piece, n);
    len += n;
    return true;
  });
}

HistoryFile::Load HistoryFile::load() {
  static_assert(History::kDayFileBytes <= History::kFileBytes, "one buffer for both");
  triedMs_ = clock_.monotonicMs();
  size_t len;
  const util::LoadResult days = read(days_, len);
  const bool daysOk = days == util::LoadResult::kMissing ||
                      (days == util::LoadResult::kLoaded && history_.restoreDays(buf_, len));
  const util::LoadResult hours = read(file_, len);
  const bool hoursOk = hours == util::LoadResult::kMissing ||
                       (hours == util::LoadResult::kLoaded && history_.restore(buf_, len));
  if (!daysOk || !hoursOk) return Load::kDropped;
  return hours == util::LoadResult::kMissing ? Load::kMissing : Load::kLoaded;
}

HistoryFile::Save HistoryFile::tick() {
  return clock_.monotonicMs() - triedMs_ < kEveryMs ? Save::kNothing : saveNow();
}

HistoryFile::Save HistoryFile::saveNow() {
  const uint32_t recorded = history_.recorded(), days = history_.dayChanges();
  if ((recorded == saved_ && days == savedDays_) || !history_.clocked()) return Save::kNothing;
  triedMs_ = clock_.monotonicMs();
  // kReplace: a file that could not be read is given up. The counts of the last days are not
  // worth more than those of the days to come.
  if (recorded != saved_) {
    const size_t len = history_.save(buf_);
    if (!len || !file_.save(buf_, len, util::SaveMode::kReplace)) return Save::kFailed;
    saved_ = recorded;
  }
  if (days != savedDays_) {
    if (!days_.save(buf_, history_.saveDays(buf_), util::SaveMode::kReplace)) return Save::kFailed;
    savedDays_ = days;
  }
  return Save::kSaved;
}

}  // namespace diag
