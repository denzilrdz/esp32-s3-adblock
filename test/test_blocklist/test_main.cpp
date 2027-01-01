// Tests for lib/core/blocklist: hashing, file format validation, memory/file
// indexes, parent-domain matching, custom allow/block rules, collisions, and the
// lock-free index swap under concurrent readers.

#include <unity.h>

#include <atomic>
#include <cstring>
#include <memory>
#include <set>
#include <string>
#include <thread>
#include <vector>

#include "blocklist/format.h"
#include "blocklist/hash.h"
#include "blocklist/index.h"
#include "blocklist/matcher.h"
#include "fakes/blocklist_builder.h"
#include "fakes/heap_memory.h"
#include "fakes/mem_file_system.h"

using namespace blocklist;
using testbl::Bytes;

void setUp() {}
void tearDown() {}

static uint64_t h(const char* s) {
  return hashDomain(s, strlen(s));
}

static std::unique_ptr<IIndex> memIndex(const Bytes& file) {
  auto owner = std::make_shared<Bytes>(file);
  Header hdr;
  parseHeader(owner->data(), owner->size(), hdr);
  return std::make_unique<MemoryIndex>(owner->data() + kHeaderSize, hdr.count, owner);
}

static Limits small() {
  Limits l;
  l.minEntries = 1;
  return l;
}

// --- hashing ------------------------------------------------------------------------

static void test_hash_matches_python_golden_values() {
  // Same values as tools/test_build_blocklist.py: change both together.
  TEST_ASSERT_TRUE(h("ads.example.com") == 0x3158979aa55eull);
  TEST_ASSERT_TRUE(h("doubleclick.net") == 0x04cd127775cdull);
  TEST_ASSERT_TRUE(h("example.com") == 0x46634e2714c6ull);
  TEST_ASSERT_EQUAL_HEX32(0x3158, bucketOf(h("ads.example.com")));
  TEST_ASSERT_EQUAL_HEX32(0x979aa55e, suffixOf(h("ads.example.com")));
}

// --- format -------------------------------------------------------------------------

static void test_valid_file_passes_full_validation() {
  MemFileSystem fs;
  fs.put("/bl.bin", testbl::build(testbl::syntheticNames(5000)));
  Header hdr;
  TEST_ASSERT_EQUAL(static_cast<int>(FormatError::kNone),
                    static_cast<int>(validateFile(fs, "/bl.bin", small(), &hdr)));
  TEST_ASSERT_EQUAL_UINT32(5000, hdr.count);
  TEST_ASSERT_TRUE(hdr.buildTime == 1792000000);
}

static void assertInvalid(FormatError want, const Bytes& file, Limits limits = small()) {
  MemFileSystem fs;
  fs.put("/bl.bin", file);
  TEST_ASSERT_EQUAL_STRING(formatErrorName(want),
                           formatErrorName(validateFile(fs, "/bl.bin", limits, nullptr)));
  // The streaming validator (download path) must agree on header/size/CRC errors.
  if (want != FormatError::kBadBuckets && want != FormatError::kUnsorted) {
    StreamValidator v(limits);
    for (size_t i = 0; i < file.size(); i += 777)
      v.feed(file.data() + i, std::min<size_t>(777, file.size() - i));
    TEST_ASSERT_EQUAL_STRING(formatErrorName(want), formatErrorName(v.finish()));
  }
}

static int ticks = 0;
static void countTick() {
  ticks++;
}

static void test_validation_reports_progress_for_large_files() {
  MemFileSystem fs;
  fs.put("/bl.bin", testbl::build(testbl::syntheticNames(100000)));  // ~650 KB
  ticks = 0;
  TEST_ASSERT_EQUAL(static_cast<int>(FormatError::kNone),
                    static_cast<int>(validateFile(fs, "/bl.bin", small(), nullptr, countTick)));
  TEST_ASSERT_TRUE(ticks >= 10);  // the watchdog gets fed during long validations
}

// Counts reads, and how many went by without a tick.
class CountingFs final : public hal::IFileSystem {
 public:
  explicit CountingFs(MemFileSystem& fs) : fs_(fs) {}
  std::unique_ptr<hal::IFile> open(const char* path, hal::FileMode mode) override {
    return std::make_unique<File>(fs_.open(path, mode));
  }
  bool exists(const char* path) const override { return fs_.exists(path); }
  bool remove(const char* path) override { return fs_.remove(path); }
  bool rename(const char* from, const char* to) override { return fs_.rename(from, to); }
  size_t freeBytes() const override { return fs_.freeBytes(); }

  static size_t sinceTick, longest, ticks;
  static void tick() {
    sinceTick = 0;
    ticks++;
  }
  static void reset() { sinceTick = longest = ticks = 0; }

 private:
  class File final : public hal::IFile {
   public:
    explicit File(std::unique_ptr<hal::IFile> f) : f_(std::move(f)) {}
    size_t read(uint8_t* buf, size_t len) override {
      const size_t n = f_->read(buf, len);
      longest = std::max(longest, sinceTick += n);
      return n;
    }
    size_t write(const uint8_t* buf, size_t len) override { return f_->write(buf, len); }
    bool seek(size_t pos) override { return f_->seek(pos); }
    size_t size() const override { return f_->size(); }
    bool flush() override { return f_->flush(); }

   private:
    std::unique_ptr<hal::IFile> f_;
  };
  MemFileSystem& fs_;
};
size_t CountingFs::sinceTick = 0;
size_t CountingFs::longest = 0;
size_t CountingFs::ticks = 0;

// On the device the callback also lets other tasks run (two watchdog restarts, 2026-12): it
// must come regularly in both passes and while loading, also when all names share a bucket.
// The limits are written out on purpose: a larger kProgressBytes must fail here.
static void test_validation_never_reads_long_without_a_tick() {
  std::vector<uint64_t> oneBucket;
  for (uint64_t i = 0; i < 200000; i++) oneBucket.push_back((uint64_t{0x1234} << 32) | i);
  for (const Bytes& file :
       {testbl::build(testbl::syntheticNames(200000)), testbl::buildFromHashes(oneBucket)}) {
    MemFileSystem mem;
    mem.put("/bl.bin", file);
    CountingFs fs(mem);
    CountingFs::reset();
    TEST_ASSERT_EQUAL_STRING(
        formatErrorName(FormatError::kNone),
        formatErrorName(validateFile(fs, "/bl.bin", small(), nullptr, CountingFs::tick)));
    TEST_ASSERT_LESS_OR_EQUAL(18 * 1024, CountingFs::longest);  // 16 KB + read-ahead
    // Both passes read the file once: no fewer calls, and not many more (each one sleeps).
    TEST_ASSERT_GREATER_OR_EQUAL(2 * file.size() / (18 * 1024), CountingFs::ticks);
    TEST_ASSERT_LESS_OR_EQUAL(2 * file.size() / (16 * 1024) + 2, CountingFs::ticks);

    CountingFs::reset();
    Bytes loaded(file.size());
    auto f = fs.open("/bl.bin", hal::FileMode::kRead);
    TEST_ASSERT_EQUAL(file.size(), readInto(*f, loaded.data(), loaded.size(), CountingFs::tick));
    TEST_ASSERT_TRUE(loaded == file);
    TEST_ASSERT_LESS_OR_EQUAL(16 * 1024, CountingFs::longest);
    TEST_ASSERT_EQUAL(file.size() / (16 * 1024), CountingFs::ticks);
  }
}

static void test_loading_stops_at_a_read_error() {
  MemFileSystem fs;
  fs.put("/bl.bin", Bytes(50000, 7));
  fs.shortReadPath = "/bl.bin";
  fs.shortReadAt = 30000;
  Bytes out(50000);
  auto f = fs.open("/bl.bin", hal::FileMode::kRead);
  TEST_ASSERT_EQUAL(30000, readInto(*f, out.data(), out.size()));
}

static void test_corrupt_files_are_rejected() {
  const Bytes good = testbl::build(testbl::syntheticNames(2000));
  Bytes f = good;
  f[0] = 'X';
  assertInvalid(FormatError::kBadMagic, f);
  f = good;
  f[4] = 1;
  assertInvalid(FormatError::kBadVersion, f);
  f = good;
  f[5] = 40;  // a 40-bit (upstream) list is not accepted
  assertInvalid(FormatError::kBadParams, f);
  f = good;
  f[f.size() - 1] ^= 0xFF;  // flipped bit in the payload
  assertInvalid(FormatError::kBadCrc, f);
  f = Bytes(good.begin(), good.end() - 4);  // truncated download
  assertInvalid(FormatError::kSizeMismatch, f);
  f = good;
  f.push_back(0);  // trailing junk
  assertInvalid(FormatError::kSizeMismatch, f);
  assertInvalid(FormatError::kTooShort, Bytes(good.begin(), good.begin() + 10));
  Limits strict;
  strict.minEntries = 5000;
  assertInvalid(FormatError::kTooFewEntries, good, strict);
  strict.minEntries = 1;
  strict.maxEntries = 100;
  assertInvalid(FormatError::kTooManyEntries, good, strict);
}

static void test_a_read_error_is_not_reported_as_corruption() {
  MemFileSystem fs;
  const Bytes good = testbl::build(testbl::syntheticNames(2000));
  fs.put("/bl.bin", good);
  fs.shortReadPath = "/bl.bin";
  for (size_t at : {size_t{0}, size_t{10}, kHeaderSize, size_t{100000}, good.size() - 1}) {
    fs.shortReadAt = at;
    TEST_ASSERT_EQUAL_STRING(formatErrorName(FormatError::kIoError),
                             formatErrorName(validateFile(fs, "/bl.bin", small(), nullptr)));
  }
}

static void test_structural_corruption_with_valid_crc_is_rejected() {
  // A writer bug (not transport corruption): CRC is right but the data is wrong.
  const Bytes good = testbl::build(testbl::syntheticNames(2000));
  Bytes f = good;
  // Find a bucket with >= 2 entries and swap its first two suffixes.
  for (uint32_t b = 0; b < kBucketCount; b++) {
    uint32_t s = util::readU32Le(&f[kHeaderSize + 4 * b]), e = util::readU32Le(&f[kHeaderSize + 4 * (b + 1)]);
    if (e - s >= 2) {
      uint8_t* p = &f[kHeaderSize + kBucketTableBytes + 4 * s];
      uint8_t tmp[4];
      memcpy(tmp, p, 4);
      memcpy(p, p + 4, 4);
      memcpy(p + 4, tmp, 4);
      break;
    }
  }
  testbl::fixCrc(f);
  assertInvalid(FormatError::kUnsorted, f);

  f = good;
  util::writeU32Le(&f[kHeaderSize + 4 * 100], 0xFFFFFF);  // bucket start beyond N
  testbl::fixCrc(f);
  assertInvalid(FormatError::kBadBuckets, f);
}

// --- lookup -------------------------------------------------------------------------

static void test_memory_and_file_index_agree() {
  const auto names = testbl::syntheticNames(20000);
  const Bytes file = testbl::build(names);
  auto mem = memIndex(file);
  MemFileSystem fs;
  fs.put("/bl.bin", file);
  FileIndex fileIdx(fs.open("/bl.bin", hal::FileMode::kRead), 20000);
  for (size_t i = 0; i < names.size(); i += 37) {
    TEST_ASSERT_TRUE(mem->contains(h(names[i].c_str())));
    TEST_ASSERT_TRUE(fileIdx.contains(h(names[i].c_str())));
  }
  const auto absent = testbl::syntheticNames(2000, "absent");
  for (const auto& n : absent) {
    TEST_ASSERT_FALSE(mem->contains(h(n.c_str())));
    TEST_ASSERT_FALSE(fileIdx.contains(h(n.c_str())));
  }
}

static void test_large_buckets_have_no_false_negatives() {
  // Upstream's MAX_RANGE=256 clamp missed entries in crowded buckets. Force a crowded
  // bucket: 3000 hashes sharing one 16-bit prefix.
  std::vector<uint64_t> hashes;
  for (uint32_t i = 0; i < 3000; i++) hashes.push_back((uint64_t{0xABCD} << 32) | (i * 7919u));
  auto idx = memIndex(testbl::buildFromHashes(hashes));
  for (uint64_t x : hashes) TEST_ASSERT_TRUE(idx->contains(x));
  TEST_ASSERT_FALSE(idx->contains((uint64_t{0xABCD} << 32) | 1));
}

// --- matching -----------------------------------------------------------------------

struct MatchFixture {
  IndexHolder holder;
  Matcher matcher{holder};
  explicit MatchFixture(const std::vector<std::string>& names) {
    holder.publish(memIndex(testbl::build(names)));
  }
  MatchResult m(const char* name) const { return matcher.match(name, strlen(name)); }
};

static void test_parent_domain_matching() {
  MatchFixture f({"ads.example.com", "tracker.net"});
  TEST_ASSERT_EQUAL(static_cast<int>(MatchResult::kBlocked), static_cast<int>(f.m("ads.example.com")));
  TEST_ASSERT_EQUAL(static_cast<int>(MatchResult::kBlocked), static_cast<int>(f.m("x.ads.example.com")));
  TEST_ASSERT_EQUAL(static_cast<int>(MatchResult::kBlocked), static_cast<int>(f.m("a.b.c.tracker.net")));
  TEST_ASSERT_EQUAL(static_cast<int>(MatchResult::kNone), static_cast<int>(f.m("example.com")));
  TEST_ASSERT_EQUAL(static_cast<int>(MatchResult::kNone), static_cast<int>(f.m("notads.example.com")));
  TEST_ASSERT_EQUAL(static_cast<int>(MatchResult::kNone), static_cast<int>(f.m("ads.example.com.evil")));
}

static void test_a_step_tells_the_rules_from_the_list() {
  MatchFixture f({"listed.org"});
  blocklist::DomainSet block(HeapMemory::get()), allow(HeapMemory::get());
  block.add("own.org", 7);
  allow.add("good.listed.org", 15);
  block.finalize();
  allow.finalize();
  f.matcher.setCustom(std::move(block), std::move(allow));
  const auto step = [&](const char* n) { return static_cast<int>(f.matcher.step(n, strlen(n))); };
  TEST_ASSERT_EQUAL(static_cast<int>(dns::ListStep::kMainList), step("x.listed.org"));
  TEST_ASSERT_EQUAL(static_cast<int>(dns::ListStep::kAllowed), step("x.good.listed.org"));
  TEST_ASSERT_EQUAL(static_cast<int>(dns::ListStep::kOwnBlock), step("own.org"));
  TEST_ASSERT_EQUAL(static_cast<int>(dns::ListStep::kNone), step("other.org"));
}

static void test_bare_tld_is_never_matched_and_www_is_not_stripped() {
  MatchFixture f({"com", "www.listed.org"});
  TEST_ASSERT_EQUAL(static_cast<int>(MatchResult::kNone), static_cast<int>(f.m("anything.com")));
  TEST_ASSERT_EQUAL(static_cast<int>(MatchResult::kBlocked), static_cast<int>(f.m("www.listed.org")));
  TEST_ASSERT_EQUAL(static_cast<int>(MatchResult::kNone), static_cast<int>(f.m("listed.org")));
}

static void test_custom_allow_overrides_blocklist_and_custom_block_adds() {
  MatchFixture f({"example.com"});
  DomainSet allow(HeapMemory::get()), block(HeapMemory::get());
  allow.add("safe.example.com", 16);
  allow.finalize();
  block.add("extra.org", 9);
  block.finalize();
  f.matcher.setCustom(std::move(block), std::move(allow));
  TEST_ASSERT_EQUAL(static_cast<int>(MatchResult::kBlocked), static_cast<int>(f.m("ads.example.com")));
  TEST_ASSERT_EQUAL(static_cast<int>(MatchResult::kAllowed), static_cast<int>(f.m("safe.example.com")));
  TEST_ASSERT_EQUAL(static_cast<int>(MatchResult::kAllowed), static_cast<int>(f.m("cdn.safe.example.com")));
  TEST_ASSERT_EQUAL(static_cast<int>(MatchResult::kBlocked), static_cast<int>(f.m("x.extra.org")));
}

static void test_parent_allow_beats_exact_block_and_main_list() {
  MatchFixture f({"x.safe.example", "tracker.example"});
  DomainSet allow(HeapMemory::get()), block(HeapMemory::get());
  allow.add("safe.example", 12);
  block.add("x.safe.example", 14);
  block.add("extra.example", 13);
  allow.finalize();
  block.finalize();
  f.matcher.setCustom(std::move(block), std::move(allow));
  TEST_ASSERT_EQUAL(static_cast<int>(MatchResult::kAllowed), static_cast<int>(f.m("x.safe.example")));
  TEST_ASSERT_EQUAL(static_cast<int>(MatchResult::kBlocked), static_cast<int>(f.m("x.extra.example")));
  TEST_ASSERT_EQUAL(static_cast<int>(MatchResult::kBlocked), static_cast<int>(f.m("x.tracker.example")));
  TEST_ASSERT_EQUAL(static_cast<int>(MatchResult::kNone), static_cast<int>(f.m("other.example")));
}

static void test_trace_names_the_deciding_rule() {
  MatchFixture f({"tracker.example", "x.safe.example", "deep.example"});
  DomainSet allow(HeapMemory::get()), block(HeapMemory::get());
  for (const char* d : {"safe.example", "x.safe.example"}) allow.add(d, strlen(d));
  for (const char* d : {"tracker.example", "b.c.tracker.example", "safe.example"}) block.add(d, strlen(d));
  allow.finalize();
  block.finalize();
  f.matcher.setCustom(std::move(block), std::move(allow));
  const auto trace = [&](const std::string& name, MatchTrace t, MatchSource source, const char* rule) {
    const MatchResult r = f.matcher.match(name.c_str(), name.size(), &t);
    TEST_ASSERT_EQUAL_MESSAGE(static_cast<int>(source), static_cast<int>(t.source), name.c_str());
    if (source != MatchSource::kNone) TEST_ASSERT_EQUAL_STRING(rule, name.c_str() + t.offset);
    const MatchResult want = source == MatchSource::kNone          ? MatchResult::kNone
                             : source == MatchSource::kCustomAllow ? MatchResult::kAllowed
                                                                   : MatchResult::kBlocked;
    TEST_ASSERT_EQUAL_MESSAGE(static_cast<int>(want), static_cast<int>(r), name.c_str());
    return t;
  };
  // The most specific rule first, then, with that one ignored, what is left.
  const std::string a = "a.x.safe.example";
  MatchTrace t = trace(a, {}, MatchSource::kCustomAllow, "x.safe.example");
  MatchTrace skip;
  skip.skipAllow = t.offset;
  trace(a, skip, MatchSource::kCustomAllow, "safe.example");
  const std::string b = "a.b.c.tracker.example";
  t = trace(b, {}, MatchSource::kCustomBlock, "b.c.tracker.example");
  skip = MatchTrace{};
  skip.skipBlock = t.offset;
  trace(b, skip, MatchSource::kCustomBlock, "tracker.example");
  const std::string c = "tracker.example";
  skip.skipBlock = 0;
  trace(c, skip, MatchSource::kMainList, "tracker.example");
  trace("q.deep.example", {}, MatchSource::kMainList, "deep.example");
  trace("other.example", {}, MatchSource::kNone, "");
  // Without custom rules the main list is walked in another loop.
  f.matcher.setCustom(DomainSet(), DomainSet());
  trace("a.b.deep.example", {}, MatchSource::kMainList, "deep.example");
  trace("other.example", {}, MatchSource::kNone, "");
}

static void test_maximum_label_count_matches_last_parent() {
  MatchFixture f({"a.b"});
  DomainSet allow(HeapMemory::get()), block(HeapMemory::get());
  allow.add("other.example", 13);
  allow.finalize();
  block.add("extra.example", 13);
  block.finalize();
  f.matcher.setCustom(std::move(block), std::move(allow));
  std::string name;
  for (int i = 0; i < 125; i++) name += "x.";
  name += "a.b";  // 253 characters, 127 labels
  TEST_ASSERT_EQUAL(static_cast<int>(MatchResult::kBlocked), static_cast<int>(f.m(name.c_str())));
  name += ".other";
  TEST_ASSERT_EQUAL(static_cast<int>(MatchResult::kNone), static_cast<int>(f.m(name.c_str())));
}

// A set that ran out of memory must not be used: it would miss rules.
static void test_domain_set_runs_out_of_memory() {
  HeapMemory::reset();
  HeapMemory::limit = HeapMemory::used + 100;
  DomainSet set(HeapMemory::get());
  TEST_ASSERT_TRUE(set.ok());
  for (int i = 0; i < 100; i++) set.add(std::to_string(i).c_str(), std::to_string(i).size());
  TEST_ASSERT_FALSE(set.ok());
  HeapMemory::reset();
}

static void test_domain_set_sorts_and_drops_duplicates() {
  DomainSet set(HeapMemory::get());
  TEST_ASSERT_TRUE(set.reserve(3000));
  for (int i = 0; i < 3000; i++) {
    const std::string name = std::to_string(i % 1000) + ".com";
    set.add(name.c_str(), name.size());
  }
  set.finalize();
  TEST_ASSERT_TRUE(set.ok());
  TEST_ASSERT_EQUAL(1000, set.size());
  for (int i = 0; i < 1000; i++) TEST_ASSERT_TRUE(set.contains(h((std::to_string(i) + ".com").c_str())));
  TEST_ASSERT_FALSE(set.contains(h("1000.com")));
}

static void test_collision_overblocks_and_allowlist_fixes_it() {
  // A hash collision makes an innocent name look listed. Simulate it by listing the
  // innocent name's hash under a "different" entry; the allowlist must rescue it.
  std::vector<uint64_t> hashes = {h("innocent.example"), h("ads.example")};
  IndexHolder holder;
  holder.publish(memIndex(testbl::buildFromHashes(hashes)));
  Matcher matcher(holder);
  TEST_ASSERT_EQUAL(static_cast<int>(MatchResult::kBlocked),
                    static_cast<int>(matcher.match("innocent.example", 16)));
  DomainSet allow(HeapMemory::get());
  allow.add("innocent.example", 16);
  allow.finalize();
  matcher.setCustom(DomainSet(), std::move(allow));
  TEST_ASSERT_EQUAL(static_cast<int>(MatchResult::kAllowed),
                    static_cast<int>(matcher.match("innocent.example", 16)));
  TEST_ASSERT_EQUAL(static_cast<int>(MatchResult::kBlocked),
                    static_cast<int>(matcher.match("ads.example", 11)));
}

static void test_empty_holder_blocks_nothing() {
  IndexHolder holder;
  Matcher matcher(holder);
  TEST_ASSERT_EQUAL(static_cast<int>(MatchResult::kNone),
                    static_cast<int>(matcher.match("ads.example.com", 15)));
  TEST_ASSERT_EQUAL_UINT32(0, holder.count());
}

// --- swap under load ----------------------------------------------------------------

static void test_publish_while_readers_run_never_uses_freed_index() {
  // Two lists that both contain "always.example"; readers hammer lookups while the
  // writer swaps lists repeatedly. Under ASan any use-after-free aborts the test.
  const Bytes a = testbl::build({"always.example", "a-only.example"});
  const Bytes b = testbl::build({"always.example", "b-only.example"});
  IndexHolder holder;
  holder.publish(memIndex(a));
  Matcher matcher(holder);
  std::atomic<bool> stop{false};
  std::atomic<uint32_t> misses{0};
  std::vector<std::thread> readers;
  for (int t = 0; t < 4; t++)
    readers.emplace_back([&] {
      while (!stop.load()) {
        if (matcher.match("always.example", 14) != MatchResult::kBlocked) misses++;
      }
    });
  for (int i = 0; i < 300; i++) holder.publish(memIndex(i % 2 ? a : b));
  stop = true;
  for (auto& t : readers) t.join();
  TEST_ASSERT_EQUAL_UINT32(0, misses.load());  // never a moment without a list
}

static void test_two_largest_lists_fit_in_flash() {
  // The live list and a download's temp file coexist during an update (audit 2026-11:
  // at the old 1M cap they didn't, so updates failed forever after one big list).
  const size_t largest = blocklist::fileSizeFor(blocklist::Limits{}.maxEntries);
  const size_t margin = 64 * 1024;  // LittleFsFileSystem::freeBytes()
  TEST_ASSERT_TRUE(2 * largest + margin + blocklist::kOtherFilesBytes <= blocklist::kListPartitionBytes);
  TEST_ASSERT_FALSE(2 * blocklist::fileSizeFor(1000000) + margin <= blocklist::kListPartitionBytes);
}

static void test_dropping_one_allow_rule_in_place() {
  IndexHolder index;
  Matcher matcher(index);
  matcher.dropAllow(hashDomain("a.com", 5));  // nothing there
  DomainSet allow(HeapMemory::get()), block(HeapMemory::get());
  const std::vector<std::string> names = {"a.com", "b.com", "c.com", "d.com"};
  for (const auto& n : names) {
    allow.add(n.data(), n.size());
    block.add(n.data(), n.size());
  }
  allow.finalize();
  block.finalize();
  matcher.setCustom(std::move(block), std::move(allow));
  HeapMemory::allocs = 0;
  matcher.dropAllow(hashDomain("x.com", 5));
  std::set<std::string> gone;
  for (const auto& n : names) {
    matcher.dropAllow(hashDomain(n.data(), n.size()));
    gone.insert(n);
    for (const auto& m : names)
      TEST_ASSERT_EQUAL(static_cast<int>(gone.count(m) ? MatchResult::kBlocked : MatchResult::kAllowed),
                        static_cast<int>(matcher.match(m.data(), m.size())));
  }
  TEST_ASSERT_EQUAL(0, HeapMemory::allocs);
}

int main(int, char**) {
  UNITY_BEGIN();
  RUN_TEST(test_two_largest_lists_fit_in_flash);
  RUN_TEST(test_hash_matches_python_golden_values);
  RUN_TEST(test_valid_file_passes_full_validation);
  RUN_TEST(test_validation_reports_progress_for_large_files);
  RUN_TEST(test_validation_never_reads_long_without_a_tick);
  RUN_TEST(test_loading_stops_at_a_read_error);
  RUN_TEST(test_corrupt_files_are_rejected);
  RUN_TEST(test_a_read_error_is_not_reported_as_corruption);
  RUN_TEST(test_structural_corruption_with_valid_crc_is_rejected);
  RUN_TEST(test_memory_and_file_index_agree);
  RUN_TEST(test_large_buckets_have_no_false_negatives);
  RUN_TEST(test_parent_domain_matching);
  RUN_TEST(test_parent_allow_beats_exact_block_and_main_list);
  RUN_TEST(test_trace_names_the_deciding_rule);
  RUN_TEST(test_maximum_label_count_matches_last_parent);
  RUN_TEST(test_a_step_tells_the_rules_from_the_list);
  RUN_TEST(test_bare_tld_is_never_matched_and_www_is_not_stripped);
  RUN_TEST(test_custom_allow_overrides_blocklist_and_custom_block_adds);
  RUN_TEST(test_collision_overblocks_and_allowlist_fixes_it);
  RUN_TEST(test_domain_set_runs_out_of_memory);
  RUN_TEST(test_domain_set_sorts_and_drops_duplicates);
  RUN_TEST(test_empty_holder_blocks_nothing);
  RUN_TEST(test_publish_while_readers_run_never_uses_freed_index);
  RUN_TEST(test_dropping_one_allow_rule_in_place);
  return UNITY_END();
}
