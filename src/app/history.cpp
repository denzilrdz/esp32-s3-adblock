#include "app/history.h"

#include "platform/watchdog.h"

namespace app {

using hal::LogLevel;

namespace {

constexpr const char* kTag = "history";
constexpr size_t kFileBuffer = (diag::History::kFileBytes + 7) & ~size_t{7};

}  // namespace

HistoryManager::HistoryManager(hal::IFileSystem& fs, const hal::IClock& clock, hal::ILogger& log,
                               diag::QueryLogLevel level, uint32_t seed)
    : mem_(lock_.ensure() && fileLock_.valid()
               ? platform::makeLargeBuffer(kFileBuffer + diag::History::bytes())
               : nullptr),
      log_(log),
      history_(mem_ ? mem_.get() + kFileBuffer : nullptr, lock_, clock, level, seed),
      file_(history_, fs, clock, platform::flashPacing(clock), mem_.get()) {}

void HistoryManager::load() {
  if (!history_.available()) {
    log_.log(LogLevel::kWarn, kTag, "no memory for the chart counters");
    return;
  }
  if (file_.load() == diag::HistoryFile::Load::kDropped)
    log_.log(LogLevel::kWarn, kTag, "saved totals of hours or days unreadable: starting without them");
}

void HistoryManager::report(diag::HistoryFile::Save result) {
  if (result == diag::HistoryFile::Save::kFailed)
    log_.log(LogLevel::kWarn, kTag, "totals of hours and days not saved: storage is full or failing");
}

void HistoryManager::tick() {
  history_.tick();
  if (!history_.available()) return;
  platform::TryLockGuard g(fileLock_);  // a watched task: the web task may be saving
  if (g) report(file_.tick());
}

void HistoryManager::saveNow() {
  if (!history_.available()) return;
  if (!fileLock_.tryLock(2000)) return;  // the other task is saving the same counts
  report(file_.saveNow());
  fileLock_.unlock();
}

}  // namespace app
