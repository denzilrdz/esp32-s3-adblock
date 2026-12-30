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
// A load that fails part-way leaves the owner with a shorter list than the file holds.
// Saving an edit of that would lose the rest for good, so save() refuses it until a load
// succeeds or the whole content is replaced.
//
// Limit: on the device exists() opens the file too, so a file that can never be opened
// looks like one that was never saved, and is overwritten (unless a load failed before).
//
// Not thread-safe: the owner holds one lock around save() and load(). They touch flash, so
// that lock must not be one the DNS tasks take.

#include <cstddef>
#include <cstdint>
#include <functional>

#include "hal/file_system.h"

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
  SafeFile(hal::IFileSystem& fs, const char* path);

  // Finishes or undoes an interrupted save, then passes the content to `sink` in pieces
  // (none for an empty file). The sink returns false if it can't take one (no memory):
  // kFailed. After kFailed it may have seen the first part of the content.
  using Sink = std::function<bool(const char* piece, size_t len)>;
  LoadResult load(const Sink& sink);

  // The last load() failed, and nothing replaced the file since.
  bool loadIncomplete() const { return loadIncomplete_; }

  // Replaces the content. False: not saved, load() still finds the previous content.
  // Always false for kEdit while loadIncomplete().
  bool save(const void* data, size_t len, SaveMode mode = SaveMode::kEdit);

 private:
  void repair();
  bool writeNew(const uint8_t* data, size_t len);
  bool newMatches(const uint8_t* data, size_t len);

  hal::IFileSystem& fs_;
  const char* path_;
  char new_[kMaxPath + 5];
  char old_[kMaxPath + 5];
  bool loadIncomplete_ = false;
};

}  // namespace util
