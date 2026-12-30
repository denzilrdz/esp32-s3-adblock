#pragma once
// DNS rewrites on the device (ARCHITECTURE.md §5.7): the rules::RewriteTable
// in PSRAM behind a mutex, persisted to /rewrites.txt. resolve() runs in the DNS tasks
// (short lock, no allocation); add/remove/list in the web task; tick() in the
// maintenance task (restores saved rewrites once the clock is synced, saves changes
// made before that).

#include <Arduino.h>

#include <atomic>
#include <vector>

#include "dns/message.h"
#include "dns/rewrite_reply.h"
#include "hal/clock.h"
#include "hal/file_system.h"
#include "hal/logger.h"
#include "platform/rtos.h"
#include "platform/watchdog.h"
#include "rules/rewrites.h"
#include "util/safe_file.h"

namespace app {

class RewriteManager {
 public:
  RewriteManager(hal::IFileSystem& fs, const hal::IClock& clock, hal::ILogger& log)
      : fs_(fs), clock_(clock), log_(log), file_(fs, "/rewrites.txt", platform::flashPacing(clock)) {}

  bool begin();  // boot: allocate the table and load the file

  // DNS tasks. False if no rewrite applies to q.
  bool resolve(const dns::Query& q, dns::RewriteAnswer& out);
  // Web task: the same, and which entry it was (GET /api/why).
  bool explain(const dns::Query& q, dns::RewriteAnswer& out, char* rule, size_t cap);

  // Web task. A change applies at once, except kNotLoaded: the file could not be read at
  // boot, nor now, and saving would lose what is in it. `writeFailed`: it isn't on
  // flash yet, because writing failed; tick() keeps trying, but a restart before that
  // would undo it.
  // `minutes`: also rules::RewriteTable::kForGood.
  rules::RewriteStatus add(const String& domain, const String& target, uint32_t minutes, bool& writeFailed);
  rules::RewriteStatus remove(const String& domain, const String& target, bool& writeFailed);
  std::vector<rules::RewriteView> list();

  // Settings export: a copy of the permanent rewrites. Null if they can't be read, or no
  // memory (`noMemory`).
  rules::RewriteTablePtr permanent(bool& noMemory);
  // Settings import: `next` replaces the permanent rewrites, also over a file that can't be
  // read. Saved before it applies. False: nothing changed, storage failed or `noMemory`.
  // `dropped`: timed rewrites that had to go (RewriteTable::replacePermanent()).
  bool replacePermanent(const rules::RewriteTable& next, size_t& dropped, bool& noMemory);

  void tick();  // maintenance task, every few seconds

 private:
  // Reads the file into the table; false (logged) if it can't be read to its end. Caller
  // holds fileLock_, not mutex_. `boot`: the part that was read is used anyway.
  bool load(bool boot);
  bool loaded();  // tries again if that failed at boot
  // Writes the table if it changed since the last save. Serializes under mutex_ (short)
  // and writes the file outside it, so DNS lookups never wait for flash. Waiting: the
  // end of a timed rewrite is unknown without the clock (the others are saved; tick() writes
  // the rest once it is known), or the file was not loaded completely (it is left
  // alone until loaded() succeeds). Failed: a write error (retried after a minute).
  enum class SaveResult { kSaved, kWaiting, kFailed };
  SaveResult save();        // web task: waits for fileLock_
  SaveResult saveLocked();  // caller holds fileLock_, not mutex_

  hal::IFileSystem& fs_;
  const hal::IClock& clock_;
  hal::ILogger& log_;
  rules::RewriteTable* table_ = nullptr;  // PSRAM, lives for the whole uptime
  platform::Mutex mutex_;
  platform::LongLock fileLock_;   // one save at a time; tick() only tries it (watched task)
  util::SafeFile file_;           // fileLock_
  uint32_t changes_ = 0;          // bumped on every change (mutex_)
  uint32_t saved_ = 0;            // changes_ at the last successful save (mutex_)
  uint32_t savedPart_ = 0;        // changes_ at the last save without the timed ones (mutex_)
  uint64_t retryAtMs_ = 0;        // after a failed write
  std::atomic<size_t> count_{0};  // lets resolve() skip the lock when there is nothing
};

}  // namespace app
