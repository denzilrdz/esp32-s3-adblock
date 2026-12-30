#pragma once
// On-flash blocklist format v2 (ARCHITECTURE.md §6.1), all integers little-endian:
//
//   0   4   magic "ADBL"
//   4   1   version = 2
//   5   1   hash_bits = 48
//   6   1   prefix_bits = 16
//   7   1   flags = 0
//   8   4   entry count N
//   12  4   CRC-32 of everything after the header
//   16  8   build time (unix seconds)
//   24  8   reserved = 0
//   32      uint32 bucket_start[65537]  (monotonic, [0] == 0, [65536] == N)
//   ...     uint32 suffix[N]            (strictly ascending within each bucket)

#include <cstddef>
#include <cstdint>

#include "blocklist/hash.h"
#include "hal/file_system.h"

namespace blocklist {

constexpr size_t kHeaderSize = 32;
constexpr size_t kBucketTableEntries = kBucketCount + 1;
constexpr size_t kBucketTableBytes = kBucketTableEntries * 4;
constexpr uint8_t kFormatVersion = 2;

struct Header {
  uint32_t count = 0;
  uint32_t crc = 0;
  int64_t buildTime = 0;
};

inline size_t fileSizeFor(uint32_t count) {
  return kHeaderSize + kBucketTableBytes + size_t{4} * count;
}

enum class FormatError {
  kNone,
  kTooShort,
  kBadMagic,
  kBadVersion,
  kBadParams,
  kSizeMismatch,
  kTooManyEntries,
  kTooFewEntries,
  kBadCrc,
  kBadBuckets,
  kUnsorted,
  kIoError,
};

const char* formatErrorName(FormatError e);

// Parses and checks the 32-byte header.
FormatError parseHeader(const uint8_t* data, size_t len, Header& out);

// Writes a header (used by tests and the dashboard upload path).
void writeHeader(uint8_t out[kHeaderSize], uint32_t count, uint32_t crc, int64_t buildTime);

// Flash for lists: the LittleFS ("spiffs") partition in partitions_16MB.csv
// (tools/test_blocklist_tool.py checks they match). The live list and a download's
// temp file must fit side by side, with the 64 KB LittleFsFileSystem::freeBytes()
// margin and room for the small settings files.
constexpr size_t kListPartitionBytes = 0x7E0000;
constexpr size_t kOtherFilesBytes = 192 * 1024;  // rules, rewrites, bans, LittleFS metadata

// The most names a list may have. Was 1M until the 2026-11 audit: two 4.26 MB files
// don't fit in 8.26 MB, so a 1M-name list installed once and every later update then
// failed with "not enough flash". 900k: 2 x 3.86 MB + margins fit (test_blocklist).
constexpr uint32_t kMaxListEntries = 900000;

// The cap before the 2026-11 change. A list already on flash may be up to this big
// (it was valid when installed): boot recovery still loads it, so blocking keeps
// working; only new downloads and uploads are held to kMaxListEntries.
constexpr uint32_t kMaxStoredListEntries = 1000000;

struct Limits {
  uint32_t minEntries = 1000;
  uint32_t maxEntries = kMaxListEntries;              // downloads and uploads
  uint32_t maxStoredEntries = kMaxStoredListEntries;  // a list already on flash
  // The limits for a file that is already installed.
  Limits stored() const {
    Limits l = *this;
    if (l.maxStoredEntries > l.maxEntries) l.maxEntries = l.maxStoredEntries;
    return l;
  }
};

// Incremental validator for a download: checks the header, the total size and the
// CRC as bytes stream in, without buffering the file.
class StreamValidator {
 public:
  explicit StreamValidator(const Limits& limits) : limits_(limits) {}
  void feed(const uint8_t* data, size_t len);
  // Call after the last byte. Returns kNone if header, size and CRC are all correct.
  FormatError finish();
  // Error found so far (bad header, limits, or more bytes than the header allows);
  // lets a download abort early instead of writing megabytes of junk to flash.
  FormatError earlyError() const { return error_; }
  bool headerSeen() const { return headerChecked_; }
  const Header& header() const { return header_; }

 private:
  Limits limits_;
  uint8_t head_[kHeaderSize];
  size_t total_ = 0;
  uint32_t crc_ = 0;
  bool headerChecked_ = false;
  FormatError error_ = FormatError::kNone;
  Header header_;
};

// Called periodically during long operations: feeds the task watchdog and lets other
// tasks run.
using ProgressFn = void (*)();
// ...at least once per this many bytes read. Reads of one 4 KB flash block take 1-4 ms on the
// board (estimated, 2026-12), so other tasks wait well under 50 ms.
constexpr size_t kProgressBytes = 16 * 1024;

// Full validation of a stored file: header, size, CRC, bucket monotonicity and
// suffix ordering. Streams the file with two sequential readers; constant memory.
// `tick` (optional): see kProgressBytes.
FormatError validateFile(hal::IFileSystem& fs, const char* path, const Limits& limits, Header* out,
                         ProgressFn tick = nullptr);

// Reads `size` bytes from the start of a file into `out`. Returns how many arrived: fewer
// only at the end of the file or after a read error.
size_t readInto(hal::IFile& f, uint8_t* out, size_t size, ProgressFn tick = nullptr);

}  // namespace blocklist
