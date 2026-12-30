#pragma once
// A small file that survives a failed write and a power cut (rules, bans, rewrites).
//
// save() writes the new content next to the live file, reads it back, and only then swaps:
//
//   write <path>.new, verify -> <path> to <path>.old -> <path>.new to <path> -> delete .old
//
// (IFileSystem::rename() replaces nothing, hence the step through .old.) The live name only
// ever holds verified content, so whichever step is cut short, open() finds either the old
// or the new content: the live file if there is one, else .old. A .new file is never read:
// it may be incomplete.
//
// Not thread-safe: the owner holds one lock around save() and open(). They touch flash, so
// that lock must not be one the DNS tasks take.

#include <cstddef>
#include <cstdint>
#include <memory>

#include "hal/file_system.h"

namespace util {

class SafeFile {
 public:
  static constexpr size_t kMaxPath = 27;  // without the suffix

  // `path` must outlive the object (a literal), at most kMaxPath characters.
  SafeFile(hal::IFileSystem& fs, const char* path);

  // Finishes or undoes an interrupted save, then opens the file for reading. Null if
  // nothing was ever saved (or it can't be opened).
  std::unique_ptr<hal::IFile> open();

  // Replaces the content. False: not saved, open() still finds the previous content.
  bool save(const void* data, size_t len);

 private:
  void repair();
  bool writeNew(const uint8_t* data, size_t len);
  bool newMatches(const uint8_t* data, size_t len);

  hal::IFileSystem& fs_;
  const char* path_;
  char new_[kMaxPath + 5];
  char old_[kMaxPath + 5];
};

}  // namespace util
