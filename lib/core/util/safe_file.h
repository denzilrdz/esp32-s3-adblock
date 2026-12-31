#pragma once
// A small file that survives a failed write and a power cut (rules, bans, rewrites).
//
// save() writes the new content next to the live file, reads it back, and only then swaps:
//
//   write <path>.new, verify -> <path> to <path>.old -> <path>.new to <path> -> delete .old
//
// (IFileSystem::rename() replaces nothing, hence the step through .old.) The live name only
// ever holds verified content, so whichever step is cut short, load() finds either the old
// or the new content: the live file if there is one, else .old. A .new file is never read:
// it may be incomplete.
//
// After a failed load, with both <path> and <path>.old there, .old may be the only readable
// copy. Replacing the content then keeps it until the new content is live:
//
//   write <path>.new, verify -> delete <path> -> <path>.new to <path> -> delete .old
//
// If this is cut short before the rename, load() finds .old. That copy can be older than the
// deleted live file: it is what an earlier save could not delete, and the live file may have
// been fine and only impossible to open at that moment.
//
// A load that fails part-way leaves the owner with a shorter list than the file holds.
// Saving an edit of that would lose the rest for good, so save() refuses it until a load
// succeeds or the whole content is replaced.
//
// Not thread-safe: the owner holds one lock around save() and load(). They touch flash, and
// save() also sleeps between writes (util::WritePacer): that lock must not be one the DNS
// tasks take, nor one a watched task waits for.

#include <cstddef>
#include <cstdint>
#include <functional>

#include "hal/file_system.h"
#include "util/write_pacer.h"

namespace util {

enum class LoadResult {
  kLoaded,
  kMissing,  // nothing was ever saved
  kFailed,   // can't be opened, or not read to its end
};

// kEdit: made from the loaded content. kReplace: doesn't depend on it (settings import).
enum class SaveMode { kEdit, kReplace };

// Length of `text` without an unfinished last line: after a failed load that line may be
// cut short, and "192.168.1.1" is not "192.168.1.10".
size_t wholeLines(const char* text, size_t len);

class SafeFile {
 public:
  static constexpr size_t kMaxPath = 27;  // without the suffix

  // `path` must outlive the object (a literal), at most kMaxPath characters.
  // With `pacing`, save() rests as long as its writes take, and a little while reading back.
  SafeFile(hal::IFileSystem& fs, const char* path, Pacing pacing = {});

  // Finishes or undoes an interrupted save, then passes the content to `sink` in pieces
  // (none for an empty file). The sink returns false if it can't take one (no memory):
  // kFailed. After kFailed it may have seen the first part of the content.
  using Sink = std::function<bool(const char* piece, size_t len)>;
  LoadResult load(const Sink& sink);

  // The last load() failed, and nothing replaced the file since.
  bool loadIncomplete() const { return loadIncomplete_; }
  // Instead of load(), at boot: leaves a file that is there for later. Until a load()
  // succeeds it counts as incomplete.
  void skipLoad() { loadIncomplete_ = fs_.exists(path_) || fs_.exists(old_); }
  // For the owner: what load() passed on could not be kept (no memory).
  void markIncomplete() { loadIncomplete_ = true; }

  // Replaces the content. False: not saved, load() still finds the previous content (after
  // a failed load possibly .old, see above).
  // Always false for kEdit while loadIncomplete().
  bool save(const void* data, size_t len, SaveMode mode = SaveMode::kEdit);

  // Deletes the content, so that load() finds nothing. False: some of it is still there.
  bool erase();

 private:
  bool restoreLive();
  bool moveLiveAside();
  bool writeNew(const uint8_t* data, size_t len, WritePacer& pacer);
  bool newMatches(const uint8_t* data, size_t len, WritePacer& pacer);
  // op(), after the rest still due for the writes before it.
  template <typename Op>
  auto paced(WritePacer& pacer, Op op) -> decltype(op()) {
    return pacing_.clock && pacing_.sleep ? pacer.run(*pacing_.clock, op, pacing_.sleep) : op();
  }

  hal::IFileSystem& fs_;
  const char* path_;
  Pacing pacing_;
  char new_[kMaxPath + 5];
  char old_[kMaxPath + 5];
  bool loadIncomplete_ = false;
};

}  // namespace util
