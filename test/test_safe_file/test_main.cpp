// Tests for lib/core/util/safe_file (rules, bans and rewrites on flash: failed writes and
// power cuts) and lib/core/rules/rule_list (edits that are saved before they are applied).

#include <unity.h>

#include <algorithm>
#include <functional>
#include <memory>
#include <string>
#include <vector>

#include "fakes/fake_clock.h"
#include "fakes/mem_file_system.h"
#include "rules/rule_list.h"
#include "util/safe_file.h"
#include "util/write_pacer.h"

using rules::RuleStatus;
using util::LoadResult;
using util::SafeFile;
using util::SaveMode;

static constexpr const char* kPath = "/custom.txt";
static constexpr const char* kNew = "/custom.txt.new";
static constexpr const char* kOld = "/custom.txt.old";
static const std::string kBefore = "ads.example.com\ntracker.example.net\n";
static const std::string kAfter = "ads.example.com\ntracker.example.net\nnew.example.org\n";
static const std::string kNothing = "<no file>";

static std::unique_ptr<MemFileSystem> fs;

void setUp() {
  fs = std::make_unique<MemFileSystem>();
}
void tearDown() {
  fs.reset();
}

static MemFileSystem::Bytes bytes(const std::string& s) {
  return MemFileSystem::Bytes(s.begin(), s.end());
}

static std::string load(MemFileSystem& from) {
  std::string s;
  const auto r = SafeFile(from, kPath).load([&](const char* p, size_t n) {
    s.append(p, n);
    return true;
  });
  return r == LoadResult::kLoaded ? s : r == LoadResult::kMissing ? kNothing : "<failed>";
}

static bool save(const std::string& s) {
  return SafeFile(*fs, kPath).save(s.data(), s.size());
}

static void expectText(const std::string& want, const std::string& got) {
  TEST_ASSERT_EQUAL_STRING(want.c_str(), got.c_str());
}

// Older firmware knows only the live name: it must be there, with nothing left beside it.
static void expectOnlyLive(const std::string& want, const MemFileSystem& in) {
  TEST_ASSERT_EQUAL(1, in.files().size());
  TEST_ASSERT_NOT_NULL(in.get(kPath));
  TEST_ASSERT_TRUE(*in.get(kPath) == bytes(want));
}

static void test_save_then_load() {
  expectText(kNothing, load(*fs));
  TEST_ASSERT_TRUE(save(kBefore));
  expectOnlyLive(kBefore, *fs);
  TEST_ASSERT_TRUE(save(kAfter));
  expectOnlyLive(kAfter, *fs);
  expectText(kAfter, load(*fs));
}

static void test_an_empty_list_is_saved_as_an_empty_file() {
  TEST_ASSERT_TRUE(save(kBefore));
  TEST_ASSERT_TRUE(SafeFile(*fs, kPath).save(nullptr, 0));
  expectOnlyLive("", *fs);
}

static void test_reads_a_file_written_by_older_firmware() {
  fs->put(kPath, bytes(kBefore));
  expectText(kBefore, load(*fs));
}

// Each fault: save() says so, and the previous content is what a load finds.
static void expectRefused(const std::string& before) {
  TEST_ASSERT_FALSE(save(kAfter));
  expectText(before, load(*fs));
}

static void test_failed_saves_keep_the_previous_content() {
  for (const bool had : {true, false}) {
    const std::string before = had ? kBefore : kNothing;
    const auto fresh = [&](size_t capacity = 4096) {
      fs = std::make_unique<MemFileSystem>(capacity);
      if (had) fs->put(kPath, bytes(kBefore));
    };
    fresh();
    fs->failOpenWrite = true;
    expectRefused(before);

    fresh((had ? kBefore.size() : 0) + kAfter.size() - 1);  // short write
    expectRefused(before);
    TEST_ASSERT_EQUAL(had ? 1 : 0, fs->files().size());  // no leftover on a full disk

    fresh();
    fs->corruptWritePath = kNew;
    expectRefused(before);

    fresh();
    fs->failReadPath = kNew;  // written, but can't be opened to check it
    expectRefused(before);

    fresh();
    fs->shortReadPath = kNew;
    fs->shortReadAt = 5;
    expectRefused(before);

    fresh();
    fs->failRename = true;
    expectRefused(before);

    fresh();
    fs->failRenameFrom = {kNew};  // the old file has already moved away
    TEST_ASSERT_FALSE(save(kAfter));
    if (had) expectOnlyLive(kBefore, *fs);  // back at once, not only at the next load
    expectRefused(before);
  }
}

static void test_a_failed_way_back_still_loads_the_old_content() {
  TEST_ASSERT_TRUE(save(kBefore));
  fs->failRenameFrom = {kNew, kOld};
  expectRefused(kBefore);       // read from .old, which can't be renamed
  expectRefused(kBefore);       // a second save must not give that copy up
  fs->failRenameFrom = {kOld};  // the new file can take the free place anyway
  TEST_ASSERT_TRUE(save(kAfter));
  expectText(kAfter, load(*fs));
  expectOnlyLive(kAfter, *fs);
}

static void test_a_backup_that_cannot_be_deleted_does_not_win() {
  TEST_ASSERT_TRUE(save(kBefore));
  fs->failRemovePath = kOld;
  TEST_ASSERT_TRUE(save(kAfter));  // the new content is live: that is a success
  expectText(kAfter, load(*fs));
  TEST_ASSERT_FALSE(save(kBefore));  // no room for the swap until .old goes
  expectText(kAfter, load(*fs));
  fs->failRemovePath.clear();
  TEST_ASSERT_TRUE(save(kBefore));
  expectOnlyLive(kBefore, *fs);
}

static void test_an_unverified_copy_is_never_loaded() {
  fs->put(kNew, bytes("ads.exam"));
  expectText(kNothing, load(*fs));
  TEST_ASSERT_EQUAL(0, fs->files().size());
  fs->put(kNew, bytes("ads.exam"));
  fs->put(kOld, bytes(kBefore));
  expectText(kBefore, load(*fs));
  expectOnlyLive(kBefore, *fs);
}

// Cuts the power at every step of `run` and at every step of the load that follows: the
// load finds `before` or `after`, leaves one clean file, and the next save works.
static int assertSurvivesPowerCuts(const std::string& before, const std::string& after,
                                   const std::function<void()>& run) {
  int cuts = 0;
  const auto assertLoads = [&](const MemFileSystem::Files& files) {
    MemFileSystem boot;
    boot.restore(files);
    const std::string got = load(boot);
    TEST_ASSERT_TRUE_MESSAGE(got == before || got == after, got.c_str());
    if (got == kNothing)
      TEST_ASSERT_EQUAL(0, boot.files().size());
    else
      expectOnlyLive(got, boot);
    TEST_ASSERT_TRUE(SafeFile(boot, kPath).save(kAfter.data(), kAfter.size()));
    expectOnlyLive(kAfter, boot);
  };
  const auto cut = [&] {
    cuts++;
    assertLoads(fs->files());
    MemFileSystem boot;
    boot.restore(fs->files());
    boot.onChange = [&] { assertLoads(boot.files()); };
    load(boot);
  };
  fs->onChange = cut;
  fs->onWriteStep = cut;
  run();
  fs->onChange = nullptr;
  fs->onWriteStep = nullptr;
  return cuts;
}

static void test_every_power_cut_leaves_the_old_or_the_new_content() {
  fs->put(kPath, bytes(kBefore));
  // create, half written, written, live -> old, new -> live, old deleted
  TEST_ASSERT_EQUAL(6, assertSurvivesPowerCuts(kBefore, kAfter, [] { TEST_ASSERT_TRUE(save(kAfter)); }));
  setUp();  // the first save ever
  TEST_ASSERT_EQUAL(4, assertSurvivesPowerCuts(kNothing, kAfter, [] { TEST_ASSERT_TRUE(save(kAfter)); }));
}

static void test_a_power_cut_while_undoing_a_failed_save_leaves_the_old_content() {
  fs->put(kPath, bytes(kBefore));
  fs->failRenameFrom = {kNew};
  assertSurvivesPowerCuts(kBefore, kBefore, [] { TEST_ASSERT_FALSE(save(kAfter)); });
  setUp();
  fs->put(kPath, bytes(kBefore));
  fs->corruptWritePath = kNew;
  assertSurvivesPowerCuts(kBefore, kBefore, [] { TEST_ASSERT_FALSE(save(kAfter)); });
}

// ---- loads that fail ----

static LoadResult loadInto(SafeFile& f, std::string& out, bool haveMemory = true) {
  out.clear();
  return f.load([&](const char* p, size_t n) {
    if (haveMemory) out.append(p, n);
    return haveMemory;
  });
}

static void expectLoad(LoadResult want, LoadResult got) {
  TEST_ASSERT_EQUAL(static_cast<int>(want), static_cast<int>(got));
}

static void test_a_failed_load_never_overwrites_the_good_file() {
  std::string big;  // more than one piece
  for (int i = 0; i < 40; i++) big += "host" + std::to_string(i) + ".example.com\n";
  for (int fault = 0; fault < 4; fault++) {
    setUp();
    fs->put(kPath, bytes(big));
    SafeFile f(*fs, kPath);
    std::string got;
    if (fault == 0) fs->shortReadPath = kPath, fs->shortReadAt = 300;
    if (fault == 1) fs->shortReadPath = kPath, fs->shortReadAt = 0;
    if (fault == 2) fs->failReadPath = kPath;  // exists, but can't be opened
    expectLoad(LoadResult::kFailed, loadInto(f, got, fault != 3));
    TEST_ASSERT_TRUE(f.loadIncomplete());
    if (fault == 0) expectText(big.substr(0, 300), got);  // the owner may use what there is

    TEST_ASSERT_FALSE(f.save(kAfter.data(), kAfter.size()));
    expectOnlyLive(big, *fs);

    fs->shortReadPath.clear();
    fs->failReadPath.clear();
    expectLoad(LoadResult::kLoaded, loadInto(f, got));  // the retry before the next edit
    expectText(big, got);
    TEST_ASSERT_FALSE(f.loadIncomplete());
    TEST_ASSERT_TRUE(f.save(kAfter.data(), kAfter.size()));
    expectOnlyLive(kAfter, *fs);
  }
}

static void test_replacing_the_whole_content_ends_an_incomplete_load() {
  fs->put(kPath, bytes(kBefore));
  fs->failReadPath = kPath;
  SafeFile f(*fs, kPath);
  std::string got;
  expectLoad(LoadResult::kFailed, loadInto(f, got));
  fs->failRename = true;
  TEST_ASSERT_FALSE(f.save(kAfter.data(), kAfter.size(), SaveMode::kReplace));
  TEST_ASSERT_TRUE(f.loadIncomplete());  // the old file is still there, still not loaded
  fs->failRename = false;
  TEST_ASSERT_TRUE(f.save(kAfter.data(), kAfter.size(), SaveMode::kReplace));
  TEST_ASSERT_FALSE(f.loadIncomplete());
  expectOnlyLive(kAfter, *fs);
  TEST_ASSERT_TRUE(f.save(kBefore.data(), kBefore.size()));
}

static void test_a_file_that_vanishes_after_a_failed_load_is_still_a_failure() {
  // On the device a file that can't be opened looks missing. It was there a moment ago.
  fs->put(kPath, bytes(kBefore));
  fs->shortReadPath = kPath;
  fs->shortReadAt = 5;
  SafeFile f(*fs, kPath);
  std::string got;
  expectLoad(LoadResult::kFailed, loadInto(f, got));
  const auto files = fs->files();
  fs->restore({});
  expectLoad(LoadResult::kFailed, loadInto(f, got));
  TEST_ASSERT_FALSE(f.save(kAfter.data(), kAfter.size()));
  fs->restore(files);
  fs->shortReadPath.clear();
  expectLoad(LoadResult::kLoaded, loadInto(f, got));
  expectText(kBefore, got);
}

static void test_a_backup_outlives_a_live_file_that_cannot_be_read() {
  // Power lost before the old copy was deleted, and now the new one can't be read.
  for (const bool cantOpen : {true, false}) {
    setUp();
    fs->put(kPath, bytes(kAfter));
    fs->put(kOld, bytes(kBefore));
    if (cantOpen) {
      fs->failReadPath = kPath;
      TEST_ASSERT_TRUE(fs->exists(kPath));  // IFileSystem: only a missing file is missing
    } else {
      fs->shortReadPath = kPath;
      fs->shortReadAt = 5;
    }
    const auto both = fs->files();
    SafeFile f(*fs, kPath);
    std::string got;
    expectLoad(LoadResult::kFailed, loadInto(f, got));
    TEST_ASSERT_TRUE(fs->files() == both);
    fs->corruptWritePath = kNew;
    TEST_ASSERT_FALSE(f.save(kNothing.data(), kNothing.size(), SaveMode::kReplace));
    TEST_ASSERT_TRUE(fs->files() == both);
    fs->failReadPath.clear();
    fs->shortReadPath.clear();
    expectLoad(LoadResult::kLoaded, loadInto(f, got));
    expectText(kAfter, got);
    expectOnlyLive(kAfter, *fs);
  }
}

// Live can't be read, .old can: the state a power cut and then a bad block leave behind.
static void putUnreadableLiveAndBackup() {
  setUp();
  fs->put(kPath, bytes("damaged"));
  fs->put(kOld, bytes(kBefore));
  fs->failReadPath = kPath;
}

static bool replaceUnreadable(const std::string& with) {
  SafeFile f(*fs, kPath);
  std::string got;
  expectLoad(LoadResult::kFailed, loadInto(f, got));
  const bool ok = f.save(with.data(), with.size(), SaveMode::kReplace);
  TEST_ASSERT_EQUAL(!ok, f.loadIncomplete());
  return ok;
}

static void test_a_failed_replace_keeps_the_only_readable_copy() {
  putUnreadableLiveAndBackup();
  fs->failRenameFrom = {kPath};  // live can't be moved: it needn't be
  TEST_ASSERT_TRUE(replaceUnreadable(kAfter));
  expectOnlyLive(kAfter, *fs);

  for (const bool backupMoves : {true, false}) {
    putUnreadableLiveAndBackup();
    fs->failRenameFrom = {kNew};
    if (!backupMoves) fs->failRenameFrom.insert(kOld);
    TEST_ASSERT_FALSE(replaceUnreadable(kAfter));
    fs->failReadPath.clear();
    expectText(kBefore, load(*fs));
  }

  putUnreadableLiveAndBackup();
  fs->failRemovePath = kPath;
  TEST_ASSERT_FALSE(replaceUnreadable(kAfter));
  TEST_ASSERT_TRUE(*fs->get(kOld) == bytes(kBefore));
}

static void test_a_power_cut_while_replacing_keeps_a_readable_copy() {
  for (const bool swapFails : {false, true}) {
    putUnreadableLiveAndBackup();
    if (swapFails) fs->failRenameFrom = {kNew};
    int cuts = 0;
    const auto cut = [&] {
      cuts++;
      MemFileSystem boot;
      boot.restore(fs->files());
      const bool damaged = boot.exists(kPath) && *boot.get(kPath) == bytes("damaged");
      if (damaged) boot.failReadPath = kPath;
      const std::string got = load(boot);
      if (damaged) {
        expectText("<failed>", got);  // and the backup is still there for a later save
        TEST_ASSERT_NOT_NULL(boot.get(kOld));
        TEST_ASSERT_TRUE(*boot.get(kOld) == bytes(kBefore));
      } else {
        TEST_ASSERT_TRUE_MESSAGE(got == kBefore || got == kAfter, got.c_str());
        expectOnlyLive(got, boot);
      }
    };
    fs->onChange = cut;
    fs->onWriteStep = cut;
    TEST_ASSERT_EQUAL(!swapFails, replaceUnreadable(kAfter));
    fs->onChange = nullptr;
    fs->onWriteStep = nullptr;
    // create, half, written, live deleted, new -> live, .old deleted
    // or: ..., live deleted, .old -> live, new deleted
    TEST_ASSERT_EQUAL(6, cuts);
  }
}

static void test_without_a_file_system_nothing_loads_or_saves() {
  fs->put(kPath, bytes(kBefore));
  fs->unmounted = true;
  SafeFile f(*fs, kPath);
  std::string got;
  expectLoad(LoadResult::kFailed, loadInto(f, got));  // "never saved" would export as empty
  TEST_ASSERT_FALSE(f.save(kAfter.data(), kAfter.size()));
  TEST_ASSERT_FALSE(f.save(kAfter.data(), kAfter.size(), SaveMode::kReplace));
  expectLoad(LoadResult::kFailed, loadInto(f, got));
}

// Rests between flash writes ------------------------------------------------------------

static FakeClock paceClock;
static uint32_t sleeps, sleptMs, longestSleepMs;

static void sleepOnFakeClock(uint32_t ms) {
  paceClock.advanceMs(ms);
  sleeps++;
  sleptMs += ms;
  longestSleepMs = std::max(longestSleepMs, ms);
}

struct PacedSave {
  uint32_t writes = 0;
  uint32_t writeRests = 0;  // slept before the read-back
  uint32_t writeSleptMs = 0;
  uint32_t mostWritesInARow = 0;  // without a sleep
};

// Saves `text` with every flash write taking `writeMs`. Each write is checked to be small.
static PacedSave pacedSave(const std::string& text, uint32_t writeMs) {
  sleeps = sleptMs = longestSleepMs = 0;
  PacedSave r;
  uint32_t inARow = 0, sleepsSeen = 0;
  size_t before = 0;
  fs->onWrite = [&] {
    inARow = sleeps == sleepsSeen ? inARow + 1 : 1;
    sleepsSeen = sleeps;
    r.mostWritesInARow = std::max(r.mostWritesInARow, inARow);
    r.writes++;
    r.writeRests = sleeps;
    r.writeSleptMs = sleptMs;
    const size_t now = fs->get(kNew)->size();
    TEST_ASSERT_LESS_OR_EQUAL(4096, now - before);
    before = now;
    paceClock.advanceMs(writeMs);
  };
  SafeFile f(*fs, kPath, util::Pacing{&paceClock, sleepOnFakeClock});
  TEST_ASSERT_TRUE(f.save(text.data(), text.size()));
  fs->onWrite = nullptr;
  expectOnlyLive(text, *fs);
  return r;
}

// 1000 rules of 253 characters, as an import can hold: ~62 blocks of 4 KB.
static std::string fullList() {
  return std::string(1000 * 254, 'a');
}

static void test_a_long_save_rests_between_its_writes() {
  const PacedSave r = pacedSave(fullList(), 40);
  TEST_ASSERT_EQUAL(63, r.writes);  // 62.01 blocks
  TEST_ASSERT_EQUAL(1, r.mostWritesInARow);
  TEST_ASSERT_EQUAL(62 * 40, r.writeSleptMs);  // as long as the writes took
  TEST_ASSERT_LESS_OR_EQUAL(util::WritePacer::kMaxSleepMs, longestSleepMs);
}

static void test_reading_a_long_file_back_gives_way_too() {
  pacedSave(fullList(), 0);  // the writes themselves need no rest
  TEST_ASSERT_EQUAL(1000 * 254 / (16 * 1024), sleeps);
  TEST_ASSERT_LESS_OR_EQUAL(5, longestSleepMs);
}

static void test_a_slow_write_is_split_into_short_sleeps() {
  // The sleep hook feeds the watchdog of the maintenance task (rewrites): often enough.
  const PacedSave r = pacedSave(std::string(3 * 4096, 'a'), 900);
  TEST_ASSERT_EQUAL(3, r.writes);
  TEST_ASSERT_EQUAL(2 * 900, r.writeSleptMs);
  TEST_ASSERT_EQUAL(util::WritePacer::kMaxSleepMs, longestSleepMs);
}

static void test_a_normal_edit_hardly_waits() {
  pacedSave(kAfter, 40);
  TEST_ASSERT_LESS_OR_EQUAL(40, sleptMs);  // at most as long as its one write
  pacedSave(kAfter, util::WritePacer::kMinSleepMs - 1);
  TEST_ASSERT_EQUAL(0, sleeps);
  pacedSave(std::string(3 * 4096, 'a'), 1);
  TEST_ASSERT_EQUAL(0, sleeps);
}

static void test_a_paced_save_that_fails_keeps_the_previous_content() {
  TEST_ASSERT_TRUE(save(kBefore));
  const std::string text = fullList();
  fs->corruptWritePath = kNew;
  SafeFile f(*fs, kPath, util::Pacing{&paceClock, sleepOnFakeClock});
  TEST_ASSERT_FALSE(f.save(text.data(), text.size()));
  fs->corruptWritePath.clear();
  expectOnlyLive(kBefore, *fs);
  MemFileSystem small(100 * 1024);  // full part-way
  SafeFile g(small, kPath, util::Pacing{&paceClock, sleepOnFakeClock});
  TEST_ASSERT_TRUE(g.save(kBefore.data(), kBefore.size()));
  TEST_ASSERT_FALSE(g.save(text.data(), text.size()));
  expectOnlyLive(kBefore, small);
}

static void test_the_owner_can_reject_what_it_loaded() {
  fs->put(kPath, bytes(kBefore));
  SafeFile f(*fs, kPath);
  std::string got;
  expectLoad(LoadResult::kLoaded, loadInto(f, got));
  f.markIncomplete();
  TEST_ASSERT_FALSE(f.save(kAfter.data(), kAfter.size()));
  expectLoad(LoadResult::kLoaded, loadInto(f, got));
  TEST_ASSERT_TRUE(f.save(kAfter.data(), kAfter.size()));
}

static void test_missing_and_empty_files_are_complete() {
  SafeFile f(*fs, kPath);
  std::string got;
  expectLoad(LoadResult::kMissing, loadInto(f, got, false));  // nothing to take
  TEST_ASSERT_FALSE(f.loadIncomplete());
  fs->put(kPath, {});
  expectLoad(LoadResult::kLoaded, loadInto(f, got, false));
  TEST_ASSERT_FALSE(f.loadIncomplete());
}

static void test_whole_lines_drops_a_cut_off_last_line() {
  const std::string t = "192.168.1.2\n192.168.1.1";
  TEST_ASSERT_EQUAL(12, util::wholeLines(t.data(), t.size()));
  TEST_ASSERT_EQUAL(12, util::wholeLines(t.data(), 12));
  TEST_ASSERT_EQUAL(0, util::wholeLines(t.data(), 11));
  TEST_ASSERT_EQUAL(0, util::wholeLines(t.data(), 0));
}

// ---- rule edits ----

using List = std::vector<std::string>;

static std::string textOf(const List& list, const rules::RuleEdit<std::string>& e) {
  std::string s(rules::ruleTextSize(list, e), '?');
  rules::writeRuleText(list, e, &s[0]);
  return s;
}

static void expectStatus(RuleStatus want, RuleStatus got) {
  TEST_ASSERT_EQUAL(static_cast<int>(want), static_cast<int>(got));
}

static void test_rule_edits_are_written_before_they_are_applied() {
  List list = {"a.com", "b.com"};
  const std::string c = "c.com", a = "a.com";
  auto e = rules::planAdd(list, c, 3);
  expectStatus(RuleStatus::kOk, e.status);
  TEST_ASSERT_TRUE(e.changes());
  expectText("a.com\nb.com\nc.com\n", textOf(list, e));
  TEST_ASSERT_EQUAL(2, list.size());  // a failed save has nothing to undo
  rules::applyEdit(list, e);
  TEST_ASSERT_TRUE((list == List{"a.com", "b.com", "c.com"}));

  e = rules::planRemove(list, a);
  expectStatus(RuleStatus::kOk, e.status);
  expectText("b.com\nc.com\n", textOf(list, e));
  rules::applyEdit(list, e);
  TEST_ASSERT_TRUE((list == List{"b.com", "c.com"}));
  expectText("b.com\nc.com\n", textOf(list, {}));  // as it is (settings import)
}

static void test_rule_edits_that_change_nothing() {
  const List list = {"a.com", "b.com"};
  const std::string a = "a.com", c = "c.com";
  auto e = rules::planAdd(list, a, 2);  // already there, even with the list full
  expectStatus(RuleStatus::kOk, e.status);
  TEST_ASSERT_FALSE(e.changes());
  e = rules::planAdd(list, c, 2);
  expectStatus(RuleStatus::kListFull, e.status);
  TEST_ASSERT_FALSE(e.changes());
  e = rules::planRemove(list, c);
  expectStatus(RuleStatus::kNotFound, e.status);
  TEST_ASSERT_FALSE(e.changes());
}

static void test_rule_reader_splits_lines_across_pieces() {
  List list;
  rules::RuleReader<std::string> r(list, 3);
  const std::string text =
      "ADS.example.com\r\n\nnot a domain\n" + std::string(400, 'x') + ".com\n*.b.com\nc.com";
  for (const char c : text) r.add(&c, 1);
  TEST_ASSERT_TRUE((list == List{"ads.example.com", "b.com"}));  // "c.com" may still go on
  TEST_ASSERT_TRUE(r.finish());
  TEST_ASSERT_TRUE((list == List{"ads.example.com", "b.com", "c.com"}));

  List few;
  rules::RuleReader<std::string> limited(few, 1);
  limited.add("a.com\nb.com\n", 12);
  TEST_ASSERT_TRUE(limited.finish());
  TEST_ASSERT_EQUAL(1, few.size());
}

// Like Arduino's String: a failed allocation leaves it empty.
struct FlakyString {
  static int failAt;  // the n-th one from now fails, 0 = none
  std::string s;
  FlakyString(const char* p) : s(failAt && --failAt == 0 ? "" : p) {}
  size_t length() const { return s.size(); }
};
int FlakyString::failAt = 0;

static void test_rule_reader_notices_lost_text() {
  const std::string text = "a.com\nb.com\nc.com";  // the last line is added by finish()
  for (int failAt = 0; failAt <= 3; failAt++) {
    FlakyString::failAt = failAt;
    std::vector<FlakyString> list;
    rules::RuleReader<FlakyString> r(list, 10);
    r.add(text.data(), text.size());
    TEST_ASSERT_EQUAL(failAt == 0, r.finish());
    TEST_ASSERT_EQUAL(failAt != 0, rules::lostText(list));
  }
}

int main(int, char**) {
  UNITY_BEGIN();
  RUN_TEST(test_save_then_load);
  RUN_TEST(test_a_long_save_rests_between_its_writes);
  RUN_TEST(test_reading_a_long_file_back_gives_way_too);
  RUN_TEST(test_a_slow_write_is_split_into_short_sleeps);
  RUN_TEST(test_a_normal_edit_hardly_waits);
  RUN_TEST(test_a_paced_save_that_fails_keeps_the_previous_content);
  RUN_TEST(test_an_empty_list_is_saved_as_an_empty_file);
  RUN_TEST(test_reads_a_file_written_by_older_firmware);
  RUN_TEST(test_failed_saves_keep_the_previous_content);
  RUN_TEST(test_a_failed_way_back_still_loads_the_old_content);
  RUN_TEST(test_a_backup_that_cannot_be_deleted_does_not_win);
  RUN_TEST(test_an_unverified_copy_is_never_loaded);
  RUN_TEST(test_every_power_cut_leaves_the_old_or_the_new_content);
  RUN_TEST(test_a_power_cut_while_undoing_a_failed_save_leaves_the_old_content);
  RUN_TEST(test_a_failed_load_never_overwrites_the_good_file);
  RUN_TEST(test_replacing_the_whole_content_ends_an_incomplete_load);
  RUN_TEST(test_a_file_that_vanishes_after_a_failed_load_is_still_a_failure);
  RUN_TEST(test_a_backup_outlives_a_live_file_that_cannot_be_read);
  RUN_TEST(test_a_failed_replace_keeps_the_only_readable_copy);
  RUN_TEST(test_a_power_cut_while_replacing_keeps_a_readable_copy);
  RUN_TEST(test_without_a_file_system_nothing_loads_or_saves);
  RUN_TEST(test_the_owner_can_reject_what_it_loaded);
  RUN_TEST(test_rule_reader_splits_lines_across_pieces);
  RUN_TEST(test_rule_reader_notices_lost_text);
  RUN_TEST(test_missing_and_empty_files_are_complete);
  RUN_TEST(test_whole_lines_drops_a_cut_off_last_line);
  RUN_TEST(test_rule_edits_are_written_before_they_are_applied);
  RUN_TEST(test_rule_edits_that_change_nothing);
  return UNITY_END();
}
