#pragma once
// The counters behind the charts on the device (ARCHITECTURE.md §4.5): diag::History with its
// tables in PSRAM, and their file. The DNS tasks only call counters().record().

#include "clients/device_store.h"
#include "diag/history.h"
#include "diag/history_file.h"
#include "hal/clock.h"
#include "hal/file_system.h"
#include "hal/logger.h"
#include "platform/psram.h"
#include "platform/rtos.h"

namespace app {

class HistoryManager final : public clients::IAddressChanges {
 public:
  HistoryManager(hal::IFileSystem& fs, const hal::IClock& clock, hal::ILogger& log, diag::QueryLogLevel level,
                 uint32_t seed);

  void load();  // boot, before DNS starts

  diag::History& counters() { return history_; }  // never null; may be unavailable

  // DNS tasks: a device has another address.
  void addressChanged(uint32_t from, uint32_t to) override { history_.addressChanged(from, to); }

  void tick();  // maintenance task, every few seconds: may write the file (at most once an hour)
  // Before a planned restart. Web or maintenance task: writes flash and sleeps (under a second).
  void saveNow();

 private:
  void report(diag::HistoryFile::Save result);

  platform::HalLock lock_;       // the DNS tasks take it: history_ only
  platform::LongLock fileLock_;  // one save at a time
  platform::LargeBuffer mem_;    // the file's buffer, then the tables
  hal::ILogger& log_;
  diag::History history_;
  diag::HistoryFile file_;
};

}  // namespace app
