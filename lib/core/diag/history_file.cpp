#include "diag/history_file.h"

#include <cstring>

namespace diag {

HistoryFile::Load HistoryFile::load() {
  triedMs_ = clock_.monotonicMs();
  size_t len = 0;
  const util::LoadResult r = file_.load([&](const char* piece, size_t n) {
    if (n > History::kFileBytes - len) return false;  // not a file of ours
    memcpy(buf_ + len, piece, n);
    len += n;
    return true;
  });
  if (r == util::LoadResult::kMissing) return Load::kMissing;
  if (r != util::LoadResult::kLoaded || !history_.restore(buf_, len)) return Load::kDropped;
  return Load::kLoaded;
}

HistoryFile::Save HistoryFile::tick() {
  return clock_.monotonicMs() - triedMs_ < kEveryMs ? Save::kNothing : saveNow();
}

HistoryFile::Save HistoryFile::saveNow() {
  const uint32_t recorded = history_.recorded();
  if (recorded == saved_ || !history_.clocked()) return Save::kNothing;
  triedMs_ = clock_.monotonicMs();
  const size_t len = history_.save(buf_);
  // kReplace: a file that could not be read is given up. The counts of the last days are not
  // worth more than those of the days to come.
  if (!len || !file_.save(buf_, len, util::SaveMode::kReplace)) return Save::kFailed;
  saved_ = recorded;
  return Save::kSaved;
}

}  // namespace diag
