#include "util/safe_file.h"

#include <cstdio>
#include <cstring>

namespace util {

using hal::FileMode;

SafeFile::SafeFile(hal::IFileSystem& fs, const char* path) : fs_(fs), path_(path) {
  snprintf(new_, sizeof(new_), "%s.new", path);
  snprintf(old_, sizeof(old_), "%s.old", path);
}

// Puts the live file back if a save stopped between its two renames, and drops the copies.
// If that fails, .old stays: open() reads it while there is no live file, and save() can't
// move a live file onto it.
void SafeFile::repair() {
  if (fs_.exists(new_)) fs_.remove(new_);
  if (!fs_.exists(old_)) return;
  if (fs_.exists(path_))
    fs_.remove(old_);
  else
    fs_.rename(old_, path_);
}

std::unique_ptr<hal::IFile> SafeFile::open() {
  repair();
  return fs_.open(fs_.exists(path_) ? path_ : old_, FileMode::kRead);
}

bool SafeFile::writeNew(const uint8_t* data, size_t len) {
  auto f = fs_.open(new_, FileMode::kWrite);
  return f && (len == 0 || f->write(data, len) == len) && f->flush();
}

// Arduino's File hides the errors of flush() and close(), so only reading the closed file
// back tells whether the data reached the flash.
bool SafeFile::newMatches(const uint8_t* data, size_t len) {
  auto f = fs_.open(new_, FileMode::kRead);
  if (!f || f->size() != len) return false;
  uint8_t buf[256];
  for (size_t at = 0; at < len;) {
    const size_t want = len - at < sizeof(buf) ? len - at : sizeof(buf);
    if (f->read(buf, want) != want || memcmp(buf, data + at, want) != 0) return false;
    at += want;
  }
  return true;
}

bool SafeFile::save(const void* data, size_t len) {
  repair();
  const uint8_t* p = static_cast<const uint8_t*>(data);
  const bool hadLive = fs_.exists(path_);
  if (!writeNew(p, len) || !newMatches(p, len) || (hadLive && !fs_.rename(path_, old_))) {
    fs_.remove(new_);
    return false;
  }
  if (!fs_.rename(new_, path_)) {
    if (hadLive) fs_.rename(old_, path_);  // if this fails too, open() reads .old
    fs_.remove(new_);
    return false;
  }
  if (hadLive) fs_.remove(old_);  // if it stays, the live file still wins
  return true;
}

}  // namespace util
