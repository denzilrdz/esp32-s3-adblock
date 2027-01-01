#pragma once
// The DNS rewrites on a device: the table and its file /rewrites.txt (ARCHITECTURE.md §5.7).
// Unlike the custom rules a change applies at once and is saved after it: a timed rewrite made
// before the clock is known can't be saved yet, as its end is unknown. Only the import is saved
// first, as it replaces everything.
//
// resolve(), explain(), list(), incomplete() and tickTimes() take the table's lock only, for a
// short time, and run in any task. For the rest the callers take turns (one more lock, which is
// held while flash is written: app::RewriteManager). Only those add or remove entries that are
// not at their end.

#include <atomic>

#include "dns/message.h"
#include "dns/rewrite_reply.h"
#include "hal/clock.h"
#include "hal/file_system.h"
#include "hal/lock.h"
#include "hal/logger.h"
#include "rules/rewrites.h"
#include "util/block.h"
#include "util/safe_file.h"

namespace rules {

class RewriteStore {
 public:
  // The tables and texts go into `memory`. `tableLock`: the DNS tasks take it for every query, so
  // it is never held across file access, logging, allocation or a merge().
  RewriteStore(hal::IFileSystem& fs, util::Pacing pacing, util::Memory memory, hal::ILock& tableLock,
               hal::ILogger& log, const hal::IClock& clock)
      : fs_(fs), memory_(memory), lock_(tableLock), log_(log), clock_(clock), file_(fs, kPath, pacing) {}

  bool begin();  // boot: makes the table and loads the file; false: no memory for it

  // DNS tasks. False if no rewrite applies to q; `out` is then as it was.
  bool resolve(const dns::Query& q, dns::RewriteAnswer& out) const;
  // The same, and which entry it was (GET /api/why).
  bool explain(const dns::Query& q, dns::RewriteAnswer& out, char* rule, size_t cap) const;
  size_t count() const { return count_; }
  size_t list(RewriteView* out, size_t max) const;
  bool permanentAt(const char* domain, const char* target) const;  // RewriteTable::permanentAt()
  // The file was not read to its end: edits are refused, what could be read applies.
  bool incomplete() const { return incomplete_; }

  // A change applies at once, except kNotLoaded: the file could not be read at boot, nor now,
  // and saving would lose what is in it. `writeFailed`: it isn't on flash yet, because writing
  // failed; saveChanges() keeps trying, but a restart before that would undo it.
  // `minutes`: also RewriteTable::kForGood.
  RewriteStatus add(const char* domain, const char* target, uint32_t minutes, bool& writeFailed);
  RewriteStatus remove(const char* domain, const char* target, bool& writeFailed);

  // Settings export: a copy of the permanent rewrites. Null if they can't be read, or no
  // memory (`noMemory`).
  RewriteTablePtr permanent(bool& noMemory);
  // Settings import: `next` replaces the permanent rewrites, also over a file that can't be
  // read. Saved before it applies. False: nothing changed, storage failed or `noMemory`.
  // `dropped`: timed rewrites that had to go (RewriteTable::merge()).
  bool replacePermanent(const RewriteTable& next, size_t& dropped, bool& noMemory);

  // The owner gives up a file that can't be read: what could be read of it stays and is saved
  // in its place, so that edits work again.
  enum class StartAgain {
    kNotNeeded,  // all rewrites were read
    kReadable,   // this time the file could be read: nothing is lost
    kDone,
    kNotSaved,  // nothing changed
    kNoMemory,  // the same: the file may be fine
  };
  StartAgain startAgain();

  // Maintenance task, every few seconds. tickTimes(): ends timed rewrites, and starts the saved
  // ones once the clock is known. saveChanges(): the file follows; after a failure at most once
  // a minute. kWaiting: the end of a timed rewrite is unknown without the clock (the others are
  // saved), or the file is incomplete and left alone.
  void tickTimes();
  enum class SaveResult { kSaved, kWaiting, kFailed };
  SaveResult saveChanges();

 private:
  static constexpr const char* kPath = "/rewrites.txt";
  static constexpr size_t kMaxText = RewriteTable::kMaxTextBytes;

  enum class Read { kOk, kDamaged, kNoMemory };
  Read load(bool boot);
  bool loaded() { return !file_.loadIncomplete() || load(false) == Read::kOk; }
  // `table`, or the one in use if null. `complete` as RewriteTable::serialize().
  bool write(const RewriteTable* table, util::SaveMode mode, bool& complete, uint32_t& gen);

  hal::IFileSystem& fs_;
  util::Memory memory_;
  hal::ILock& lock_;
  hal::ILogger& log_;
  const hal::IClock& clock_;
  util::SafeFile file_;
  RewriteTablePtr table_;  // set once, in begin(); its content: lock_
  size_t readBytes_ = 0;   // of an incomplete file: how much the table is made from
  // lock_:
  uint32_t changes_ = 0;          // bumped on every change
  uint32_t saved_ = 0;            // changes_ at the last successful save
  uint32_t savedPart_ = 0;        // changes_ at the last save without the timed ones
  uint64_t retryAtMs_ = 0;        // after a failed write
  std::atomic<size_t> count_{0};  // lets resolve() skip the lock when there is nothing
  std::atomic<bool> incomplete_{false};
};

}  // namespace rules
