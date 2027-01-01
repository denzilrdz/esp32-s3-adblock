#include "util/safe_file.h"

#include <cstdio>
#include <cstring>
#include <initializer_list>

namespace util {

using hal::FileMode;

namespace {

constexpr size_t kWritePiece = 4096;  // one flash block: about one erase between two rests
// Reads don't erase, but each one stops both cores briefly (ARCHITECTURE.md §4.2).
constexpr size_t kReadBetweenRests = 16 * 1024;
constexpr uint32_t kReadRestMs = 3;

}  // namespace

SafeFile::SafeFile(hal::IFileSystem& fs, const char* path, Pacing pacing)
    : fs_(fs), path_(path), pacing_(pacing) {
  snprintf(new_, sizeof(new_), "%s.new", path);
  snprintf(old_, sizeof(old_), "%s.old", path);
}

// Puts the live file back if a save stopped between its two renames. True if there is a
// live file.
bool SafeFile::restoreLive() {
  return fs_.exists(path_) || (fs_.exists(old_) && fs_.rename(old_, path_));
}

size_t wholeLines(const char* text, size_t len) {
  while (len && text[len - 1] != '\n') len--;
  return len;
}

LoadResult SafeFile::load(const Sink& sink) {
  if (fs_.exists(new_)) fs_.remove(new_);
  const char* from = restoreLive() ? path_ : old_;
  // Missing after a failed load: it was there a moment ago.
  if (!fs_.exists(from)) return loadIncomplete_ ? LoadResult::kFailed : LoadResult::kMissing;
  loadIncomplete_ = true;
  auto f = fs_.open(from, FileMode::kRead);
  if (!f) return LoadResult::kFailed;
  // read() returns 0 at the end and on an error alike: only the size tells them apart.
  const size_t size = f->size();
  char buf[256];
  for (size_t at = 0; at < size;) {
    const size_t n = f->read(reinterpret_cast<uint8_t*>(buf), sizeof(buf));
    if (n == 0 || !sink(buf, n)) return LoadResult::kFailed;
    at += n;
  }
  f.reset();
  // Only now: until the live file has been read, .old may be the only good copy.
  if (from == path_ && fs_.exists(old_)) fs_.remove(old_);
  loadIncomplete_ = false;
  return LoadResult::kLoaded;
}

bool SafeFile::erase() {
  bool gone = true;
  for (const char* p : {static_cast<const char*>(new_), static_cast<const char*>(old_), path_})
    gone &= !fs_.exists(p) || fs_.remove(p);
  if (gone) loadIncomplete_ = false;
  return gone;
}

bool SafeFile::writeNew(const uint8_t* data, size_t len, WritePacer& pacer) {
  auto f = fs_.open(new_, FileMode::kWrite);
  if (!f) return false;
  for (size_t at = 0; at < len;) {
    const size_t n = len - at < kWritePiece ? len - at : kWritePiece;
    if (paced(pacer, [&] { return f->write(data + at, n); }) != n) return false;
    at += n;
  }
  return paced(pacer, [&] { return f->flush(); });
}

// Arduino's File hides the errors of flush() and close(), so only reading the closed file
// back tells whether the data reached the flash.
bool SafeFile::newMatches(const uint8_t* data, size_t len, WritePacer& pacer) {
  auto f = paced(pacer, [&] { return fs_.open(new_, FileMode::kRead); });
  if (!f || f->size() != len) return false;
  uint8_t buf[256];
  for (size_t at = 0; at < len;) {
    const size_t want = len - at < sizeof(buf) ? len - at : sizeof(buf);
    if (f->read(buf, want) != want || memcmp(buf, data + at, want) != 0) return false;
    at += want;
    if (pacing_.sleep && at % kReadBetweenRests == 0) pacing_.sleep(kReadRestMs);
  }
  return true;
}

bool SafeFile::moveLiveAside() {
  return (!fs_.exists(old_) || fs_.remove(old_)) && fs_.rename(path_, old_);
}

bool SafeFile::save(const void* data, size_t len, SaveMode mode) {
  if (loadIncomplete_ && mode == SaveMode::kEdit) return false;
  const uint8_t* p = static_cast<const uint8_t*>(data);
  const bool hadLive = restoreLive();
  // An unreadable live file beside an .old one: that .old may be the only good copy, so the
  // live file goes instead, and .old stays until the new content is live.
  const bool keepOld = hadLive && loadIncomplete_ && fs_.exists(old_);
  WritePacer pacer;
  if (!writeNew(p, len, pacer) || !newMatches(p, len, pacer) ||
      (hadLive && !(keepOld ? fs_.remove(path_) : moveLiveAside()))) {
    fs_.remove(new_);
    return false;
  }
  if (!fs_.rename(new_, path_)) {
    if (hadLive) fs_.rename(old_, path_);  // if this fails too, load() reads .old
    fs_.remove(new_);
    return false;
  }
  if (hadLive) fs_.remove(old_);  // if it stays, the live file still wins
  loadIncomplete_ = false;
  return true;
}

}  // namespace util
