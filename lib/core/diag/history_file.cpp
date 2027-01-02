#include "diag/history_file.h"

#include <cstring>

namespace diag {

util::LoadResult HistoryFile::read(util::SafeFile& file, size_t& len) {
  len = 0;
  return file.load([&](const char* piece, size_t n) {
    const bool fits = n <= History::kFileBytes - len;  // else not a file of ours
    if (fits) memcpy(buf_ + len, piece, n);
    len = fits ? len + n : kTooLong;
    return fits;
  });
}

bool HistoryFile::loadDays() {
  size_t len;
  const util::LoadResult r = read(days_, len);
  if (r == util::LoadResult::kFailed && len == kTooLong) daysMode_ = util::SaveMode::kReplace;
  return r == util::LoadResult::kMissing ||
         (r == util::LoadResult::kLoaded && history_.restoreDays(buf_, len));
}

HistoryFile::Load HistoryFile::load() {
  static_assert(History::kDayFileBytes <= History::kFileBytes, "one buffer for both");
  triedMs_ = clock_.monotonicMs();
  const bool daysOk = loadDays();
  savedDays_ = history_.dayChanges();
  size_t len;
  const util::LoadResult r = read(file_, len);
  const bool hoursOk =
      r == util::LoadResult::kMissing || (r == util::LoadResult::kLoaded && history_.restore(buf_, len));
  if (!daysOk || !hoursOk) return Load::kDropped;
  return r == util::LoadResult::kMissing ? Load::kMissing : Load::kLoaded;
}

HistoryFile::Save HistoryFile::tick() {
  return clock_.monotonicMs() - triedMs_ < kEveryMs ? Save::kNothing : saveNow();
}

HistoryFile::Save HistoryFile::saveNow() {
  const uint32_t recorded = history_.recorded();
  if ((recorded == saved_ && history_.dayChanges() == savedDays_) || !history_.clocked())
    return Save::kNothing;
  triedMs_ = clock_.monotonicMs();
  // kReplace: a file that could not be read is given up. The counts of the last days are not
  // worth more than those of the days to come.
  if (recorded != saved_) {
    const size_t len = history_.save(buf_);
    if (!len || !file_.save(buf_, len, util::SaveMode::kReplace)) return Save::kFailed;
    saved_ = recorded;
  }
  // Not so the days, which would take a month to come back: what could not be read at boot is
  // read again first, and left alone while that fails: for a day, or no new day would ever be kept.
  if (days_.loadIncomplete() && daysMode_ == util::SaveMode::kEdit) {
    loadDays();
    if (days_.loadIncomplete() && ++dayReads_ >= kMaxDayReads) daysMode_ = util::SaveMode::kReplace;
  }
  const uint32_t days = history_.dayChanges();
  if (days != savedDays_) {
    if (!days_.save(buf_, history_.saveDays(buf_), daysMode_)) return Save::kFailed;
    savedDays_ = days;
  }
  return Save::kSaved;
}

}  // namespace diag
