// libFuzzer target: a blocklist file (downloaded at 02:00 or uploaded on the dashboard).
// The streaming validator used during a download, then the full validation of the
// stored file (header, size, CRC, buckets, ordering) on an in-memory file system.

#include <cstddef>
#include <cstdint>

#include "blocklist/format.h"
#include "fakes/mem_file_system.h"

extern "C" int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size) {
  blocklist::Header header;
  (void)blocklist::parseHeader(data, size, header);

  // Tiny limits so a fuzzer-sized file can be complete: the bucket table alone is
  // 256 KB, so the lists the fuzzer reaches are mostly header and size checks.
  blocklist::Limits limits;
  limits.minEntries = 0;
  limits.maxEntries = 64;
  limits.maxStoredEntries = 64;

  blocklist::StreamValidator validator(limits);
  size_t pos = 0;
  size_t step = 1;
  while (pos < size) {
    const size_t n = (size - pos < step) ? size - pos : step;
    validator.feed(data + pos, n);
    pos += n;
    step = step * 3 + 1;  // uneven chunks: headers split across reads
    if (validator.earlyError() != blocklist::FormatError::kNone) break;
  }
  (void)validator.finish();

  MemFileSystem fs;
  {
    auto f = fs.open("/list.bin", hal::FileMode::kWrite);
    if (!f) return 0;
    f->write(data, size);
  }
  blocklist::Header stored;
  (void)blocklist::validateFile(fs, "/list.bin", limits.stored(), &stored);
  return 0;
}
