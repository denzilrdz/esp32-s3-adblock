// Tests for lib/core/update: ETag handling, validation of downloads, the atomic
// file swap, failure paths that must keep the old list, and boot recovery.

#include <unity.h>

#include <cstdio>
#include <cstring>

#include <functional>
#include <string>
#include <vector>

#include "fakes/blocklist_builder.h"
#include "fakes/capturing_logger.h"
#include "fakes/fake_clock.h"
#include "fakes/fake_http_client.h"
#include "fakes/mem_file_system.h"
#include "fakes/mem_kv_store.h"
#include "update/firmware_file.h"
#include "update/updater.h"

using testbl::Bytes;
using update::BlocklistUpdater;
using update::UpdateStatus;

static MemFileSystem* fs;

class RecordingInstaller final : public update::IListInstaller {
 public:
  void prepareSwap() override {
    prepared++;
    if (!fileBacked) return;
    serving = false;
    fs->openPath.clear();
  }
  bool install(const char* path, const blocklist::Header& h) override {
    calls++;
    lastPath = path;
    lastCount = h.count;
    if (failNext > 0) {
      failNext--;
      return false;
    }
    if (succeed) serving = true;
    if (succeed && fileBacked) fs->openPath = path;
    return succeed;
  }
  bool hasActiveList() override { return serving; }
  bool matchesActiveList(uint32_t) override { return active; }
  bool active = true;
  bool serving = true;      // a list answers DNS
  bool fileBacked = false;  // ...straight from the live file: prepareSwap() ends that
  int calls = 0;
  int prepared = 0;
  std::string lastPath;
  uint32_t lastCount = 0;
  bool succeed = true;
  int failNext = 0;  // that many installs fail, then `succeed` counts again
};

static const char* kUrl = "https://example.com/blocklist.bin";
static FakeHttpClient http;
static MemKvStore kv;
static RecordingInstaller installer;
static CapturingLogger logger;
static Bytes oldList, newList;

static blocklist::Limits limits() {
  blocklist::Limits l;
  l.minEntries = 10;
  l.maxEntries = 100000;
  return l;
}

static update::UpdateReport run() {
  BlocklistUpdater u(limits(), *fs, http, kv, installer, logger);
  return u.update(kUrl);
}

void setUp() {
  delete fs;
  fs = new MemFileSystem(8 * 1024 * 1024);
  http = FakeHttpClient{};
  kv = MemKvStore{};
  installer = RecordingInstaller{};
  logger.lines.clear();
  oldList = testbl::build(testbl::syntheticNames(1000, "old"));
  newList = testbl::build(testbl::syntheticNames(1200, "new"));
  fs->put("/blocklist.bin", oldList);
}
void tearDown() {}

static void assertLiveIsOld() {
  TEST_ASSERT_NOT_NULL(fs->get("/blocklist.bin"));
  TEST_ASSERT_EQUAL(0, installer.prepared);  // failure before the swap: index untouched
  TEST_ASSERT_TRUE(*fs->get("/blocklist.bin") == oldList);
  TEST_ASSERT_FALSE(fs->exists("/blocklist.tmp"));
  TEST_ASSERT_FALSE(fs->exists("/blocklist.old"));
  TEST_ASSERT_EQUAL(0, installer.calls);
}

static void test_successful_update_swaps_file_installs_and_stores_etag() {
  http.next.body = newList;
  http.next.etag = "\"v2\"";
  const auto r = run();
  TEST_ASSERT_EQUAL_STRING("updated", update::updateStatusName(r.status));
  TEST_ASSERT_EQUAL_UINT32(1200, r.entries);
  TEST_ASSERT_TRUE(*fs->get("/blocklist.bin") == newList);
  TEST_ASSERT_FALSE(fs->exists("/blocklist.tmp"));
  TEST_ASSERT_FALSE(fs->exists("/blocklist.old"));
  TEST_ASSERT_EQUAL(1, installer.calls);
  TEST_ASSERT_EQUAL(1, installer.prepared);  // file index released before the rename
  TEST_ASSERT_EQUAL_STRING("/blocklist.bin", installer.lastPath.c_str());
  char etag[32];
  TEST_ASSERT_TRUE(kv.getString(BlocklistUpdater::kEtagKey, etag, sizeof(etag)));
  TEST_ASSERT_EQUAL_STRING("\"v2\"", etag);
}

// Board crash, 2026-12: flash erases back to back starved core 1 until the task watchdog
// restarted the board. A download must rest between its writes.
static FakeClock paceClock;
static uint64_t paceSlept;
static bool paceFed;   // the progress callback ran since the last sleep
static int paceUnfed;  // sleeps that followed another one without it

static UpdateStatus pacedDownload(uint32_t networkMs, bool pacing) {
  paceClock = FakeClock{};
  paceSlept = 0;
  paceFed = true;
  paceUnfed = 0;
  fs->put("/blocklist.bin", oldList);
  fs->onWrite = [] { paceClock.advanceMs(10); };
  http.next.body = newList;
  http.next.beforeChunk = [networkMs] { paceClock.advanceMs(networkMs); };
  BlocklistUpdater u(limits(), *fs, http, kv, installer, logger);
  u.setProgress([] { paceFed = true; });
  if (pacing)
    u.setWritePacing(paceClock, [](uint32_t ms) {
      paceClock.advanceMs(ms);
      paceSlept += ms;
      if (!paceFed) paceUnfed++;
      paceFed = false;
    });
  return u.update(kUrl).status;
}

static void test_download_rests_between_flash_writes() {
  const size_t chunks = (newList.size() + 999) / 1000;
  TEST_ASSERT_TRUE(pacedDownload(0, true) == UpdateStatus::kUpdated);
  TEST_ASSERT_EQUAL((chunks - 1) * 10, paceSlept);
  TEST_ASSERT_TRUE(*fs->get("/blocklist.bin") == newList);
  TEST_ASSERT_EQUAL(0, paceUnfed);  // the watchdog is fed after every sleep
  TEST_ASSERT_TRUE(pacedDownload(10, true) == UpdateStatus::kUpdated);
  TEST_ASSERT_EQUAL(0, paceSlept);  // waiting for the network was rest enough
  TEST_ASSERT_TRUE(pacedDownload(0, false) == UpdateStatus::kUpdated);
  TEST_ASSERT_EQUAL(0, paceSlept);
}

static void test_reports_how_long_checking_and_loading_took() {
  static int ticks;
  ticks = 0;
  paceClock = FakeClock{};
  http.next.body = newList;
  http.next.beforeChunk = [] { paceClock.advanceMs(1000); };  // the download doesn't count
  BlocklistUpdater u(limits(), *fs, http, kv, installer, logger);
  u.setProgress([] {
    ticks++;
    paceClock.advanceMs(7);
  });
  u.setWritePacing(paceClock, [](uint32_t ms) { paceClock.advanceMs(ms); });
  const auto downloaded = u.update(kUrl);
  TEST_ASSERT_TRUE(downloaded.status == UpdateStatus::kUpdated);
  TEST_ASSERT_TRUE(ticks > 0);
  TEST_ASSERT_EQUAL(ticks * 7, downloaded.checkMs);

  ticks = 0;
  fs->put("/upload.tmp", oldList);
  const auto uploaded = u.installFile("/upload.tmp");
  TEST_ASSERT_TRUE(uploaded.status == UpdateStatus::kUpdated);
  TEST_ASSERT_TRUE(ticks > 0);
  TEST_ASSERT_EQUAL(ticks * 7, uploaded.checkMs);

  http.next.status = 503;
  TEST_ASSERT_EQUAL(0, u.update(kUrl).checkMs);  // no file to check
}

static void test_sends_if_none_match_and_handles_304() {
  kv.setString(BlocklistUpdater::kEtagKey, "\"v1\"");
  kv.setString(BlocklistUpdater::kEtagUrlKey, kUrl);
  http.next.status = 304;
  const auto r = run();
  TEST_ASSERT_EQUAL_STRING("unchanged", update::updateStatusName(r.status));
  TEST_ASSERT_TRUE(r.success());
  TEST_ASSERT_EQUAL_STRING("\"v1\"", http.requests[0].ifNoneMatch.c_str());
  assertLiveIsOld();
}

static void test_no_if_none_match_when_live_list_is_missing() {
  fs->remove("/blocklist.bin");
  kv.setString(BlocklistUpdater::kEtagKey, "\"v1\"");  // stale: file was wiped
  http.next.body = newList;
  run();
  TEST_ASSERT_EQUAL_STRING("", http.requests[0].ifNoneMatch.c_str());
  TEST_ASSERT_TRUE(*fs->get("/blocklist.bin") == newList);
}

static void test_corrupt_download_keeps_old_list() {
  Bytes bad = newList;
  bad[bad.size() / 2] ^= 0x55;  // flipped bits in transit
  http.next.body = bad;
  const auto r = run();
  TEST_ASSERT_EQUAL_STRING("invalid list", update::updateStatusName(r.status));
  TEST_ASSERT_EQUAL_STRING("crc mismatch", r.detail);
  assertLiveIsOld();
  TEST_ASSERT_EQUAL(1, logger.count(hal::LogLevel::kWarn, "keeping the current list"));
}

static void test_truncated_download_keeps_old_list() {
  http.next.body = newList;
  http.next.truncateHalf = true;
  const auto r = run();
  TEST_ASSERT_EQUAL_STRING("invalid list", update::updateStatusName(r.status));
  assertLiveIsOld();
}

static void test_wrong_file_type_is_rejected_early() {
  http.next.body = Bytes(200000, '<');  // e.g. an HTML error page served with 200
  const auto r = run();
  TEST_ASSERT_EQUAL_STRING("invalid list", update::updateStatusName(r.status));
  assertLiveIsOld();
}

static void test_network_and_http_errors_keep_old_list() {
  http.next.error = hal::HttpError::kConnect;
  const auto plain = run();
  TEST_ASSERT_EQUAL_STRING("network error", update::updateStatusName(plain.status));
  TEST_ASSERT_EQUAL_STRING("connect failed", plain.detail);
  assertLiveIsOld();
  // The transport's own detail reaches the dashboard (no serial cable needed).
  http.next.detail = "hop 2 open: ESP_ERR_HTTP_CONNECT, tls -0x2700 cert 0x8, 20.1 s";
  TEST_ASSERT_EQUAL_STRING("connect failed (hop 2 open: ESP_ERR_HTTP_CONNECT, tls -0x2700 cert 0x8, 20.1 s)",
                           run().detail);
  http.next = FakeHttpClient::Response{};
  http.next.error = hal::HttpError::kTimeout;
  http.next.detail = "hop 1 read, 20.0 s";
  TEST_ASSERT_EQUAL_STRING("timeout (hop 1 read, 20.0 s)", run().detail);
  assertLiveIsOld();
  http.next = FakeHttpClient::Response{};
  http.next.error = hal::HttpError::kRedirect;  // reported apart from connect failures
  const auto redirect = run();
  TEST_ASSERT_EQUAL_STRING("network error", update::updateStatusName(redirect.status));
  TEST_ASSERT_EQUAL_STRING("redirect refused", redirect.detail);
  assertLiveIsOld();
  http.next = FakeHttpClient::Response{};
  http.next.status = 404;
  const auto r = run();
  TEST_ASSERT_EQUAL_STRING("http error", update::updateStatusName(r.status));
  TEST_ASSERT_EQUAL(404, r.httpStatus);
  assertLiveIsOld();
}

static void test_list_too_big_for_flash_is_refused() {
  delete fs;
  fs = new MemFileSystem(oldList.size() + 100000);  // not enough room for old + new
  fs->put("/blocklist.bin", oldList);
  http.next.body = newList;
  const auto r = run();
  TEST_ASSERT_EQUAL_STRING("not enough flash", update::updateStatusName(r.status));
  assertLiveIsOld();
}

static void test_identical_content_without_etag_support_is_unchanged() {
  http.next.body = oldList;  // server ignores If-None-Match
  const auto r = run();
  TEST_ASSERT_EQUAL_STRING("unchanged", update::updateStatusName(r.status));
  assertLiveIsOld();
}

static void test_rename_failure_restores_old_list_and_reloads_it() {
  installer.fileBacked = true;
  http.next.body = newList;
  fs->failRename = true;
  const auto r = run();
  TEST_ASSERT_EQUAL_STRING("filesystem error", update::updateStatusName(r.status));
  TEST_ASSERT_TRUE(*fs->get("/blocklist.bin") == oldList);
  // prepareSwap() released the index, so the old list must be installed again,
  // otherwise a file-backed board would stop blocking (fail-open).
  TEST_ASSERT_EQUAL(1, installer.prepared);
  TEST_ASSERT_EQUAL(1, installer.calls);
  TEST_ASSERT_EQUAL_UINT32(1000, installer.lastCount);
}

static void test_install_failure_is_reported() {
  http.next.body = newList;
  installer.succeed = false;
  const auto r = run();
  TEST_ASSERT_EQUAL_STRING("install failed", update::updateStatusName(r.status));
  TEST_ASSERT_FALSE(r.success());
  char etag[8];
  TEST_ASSERT_FALSE(kv.getString(BlocklistUpdater::kEtagKey, etag, sizeof(etag)));  // retry downloads again
  TEST_ASSERT_TRUE(*fs->get("/blocklist.bin") == oldList);
  TEST_ASSERT_EQUAL(1, installer.calls);  // the list in memory goes on, nothing to reload
  installer.succeed = true;
  TEST_ASSERT_EQUAL(static_cast<int>(UpdateStatus::kUpdated), static_cast<int>(run().status));
  TEST_ASSERT_TRUE(*fs->get("/blocklist.bin") == newList);
}

static void assertFailedInstallKeepsNewList() {
  http.next.body = newList;
  http.next.etag = "new";
  installer.succeed = false;
  installer.active = false;
  const auto r = run();
  TEST_ASSERT_EQUAL(static_cast<int>(UpdateStatus::kInstallFailed), static_cast<int>(r.status));
  TEST_ASSERT_FALSE(r.success());
  TEST_ASSERT_NOT_NULL(fs->get("/blocklist.bin"));
  TEST_ASSERT_TRUE(*fs->get("/blocklist.bin") == newList);
  TEST_ASSERT_FALSE(fs->exists("/blocklist.old"));
  TEST_ASSERT_EQUAL(1, installer.calls);
  char etag[8];
  TEST_ASSERT_FALSE(kv.getString(BlocklistUpdater::kEtagKey, etag, sizeof(etag)));
  const auto recovery = BlocklistUpdater::recover(*fs, limits());
  TEST_ASSERT_TRUE(recovery.haveList);
  TEST_ASSERT_EQUAL_UINT32(1200, recovery.header.count);
  // A CRC match must still install the retained file before reporting success.
  installer.succeed = true;
  TEST_ASSERT_EQUAL(static_cast<int>(UpdateStatus::kUpdated), static_cast<int>(run().status));
  TEST_ASSERT_EQUAL(2, installer.calls);
}

static void test_install_failure_without_previous_list_keeps_new_file() {
  fs->remove("/blocklist.bin");
  assertFailedInstallKeepsNewList();
}

static void test_install_failure_with_corrupt_previous_list_keeps_new_file() {
  Bytes corrupt = oldList;
  corrupt[corrupt.size() / 2] ^= 0x55;
  fs->put("/blocklist.bin", corrupt);
  assertFailedInstallKeepsNewList();
}

// A failed rollback can leave the only known-good file at .old until recovery
// succeeds. A later update must not erase it before committing a new list.
static void test_retry_preserves_only_backup_when_rename_still_fails() {
  fs->rename("/blocklist.bin", "/blocklist.old");
  http.next.body = newList;
  fs->failRename = true;
  TEST_ASSERT_EQUAL(static_cast<int>(UpdateStatus::kFsError), static_cast<int>(run().status));
  TEST_ASSERT_NOT_NULL(fs->get("/blocklist.old"));
  TEST_ASSERT_TRUE(*fs->get("/blocklist.old") == oldList);
  TEST_ASSERT_FALSE(fs->exists("/blocklist.bin"));
  fs->failRename = false;
  const auto recovery = BlocklistUpdater::recover(*fs, limits());
  TEST_ASSERT_TRUE(recovery.haveList && recovery.restoredOld);
  TEST_ASSERT_TRUE(*fs->get("/blocklist.bin") == oldList);
}

static void test_retry_rolls_back_to_existing_backup_instead_of_corrupt_live() {
  fs->rename("/blocklist.bin", "/blocklist.old");
  Bytes corrupt = oldList;
  corrupt[corrupt.size() / 2] ^= 0x55;
  fs->put("/blocklist.bin", corrupt);
  http.next.body = newList;
  installer.succeed = false;
  installer.active = false;
  TEST_ASSERT_EQUAL(static_cast<int>(UpdateStatus::kInstallFailed), static_cast<int>(run().status));
  TEST_ASSERT_NOT_NULL(fs->get("/blocklist.bin"));
  TEST_ASSERT_TRUE(*fs->get("/blocklist.bin") == oldList);
  TEST_ASSERT_FALSE(fs->exists("/blocklist.old"));
}

static void test_retry_preserves_backup_when_validation_has_io_error() {
  fs->rename("/blocklist.bin", "/blocklist.old");
  Bytes corrupt = oldList;
  corrupt[corrupt.size() / 2] ^= 0x55;
  fs->put("/blocklist.bin", corrupt);
  http.next.body = newList;
  fs->failReadPath = "/blocklist.old";
  TEST_ASSERT_EQUAL(static_cast<int>(UpdateStatus::kFsError), static_cast<int>(run().status));
  TEST_ASSERT_NOT_NULL(fs->get("/blocklist.old"));
  TEST_ASSERT_TRUE(*fs->get("/blocklist.old") == oldList);
  TEST_ASSERT_TRUE(*fs->get("/blocklist.bin") == corrupt);
  fs->failReadPath.clear();
  TEST_ASSERT_TRUE(BlocklistUpdater::recover(*fs, limits()).restoredOld);
}

static void test_failed_install_keeps_new_file_when_backup_cannot_be_read() {
  http.next.body = newList;
  installer.succeed = false;
  fs->failReadPath = "/blocklist.old";
  TEST_ASSERT_EQUAL(static_cast<int>(UpdateStatus::kInstallFailed), static_cast<int>(run().status));
  TEST_ASSERT_TRUE(*fs->get("/blocklist.bin") == newList);
  TEST_ASSERT_NOT_NULL(fs->get("/blocklist.old"));
  TEST_ASSERT_TRUE(*fs->get("/blocklist.old") == oldList);
  fs->failReadPath.clear();
  TEST_ASSERT_TRUE(BlocklistUpdater::recover(*fs, limits()).haveList);
}

static void test_retry_reclaims_backup_space_without_reboot() {
  delete fs;
  fs = new MemFileSystem(2 * newList.size() + 4096);
  fs->put("/blocklist.bin", oldList);
  http.next.body = newList;
  installer.succeed = false;
  fs->failReadPath = "/blocklist.old";
  TEST_ASSERT_EQUAL(static_cast<int>(UpdateStatus::kInstallFailed), static_cast<int>(run().status));
  TEST_ASSERT_TRUE(*fs->get("/blocklist.bin") == newList);
  TEST_ASSERT_TRUE(*fs->get("/blocklist.old") == oldList);
  TEST_ASSERT_TRUE(fs->freeBytes() < newList.size());
  fs->failReadPath.clear();
  installer.succeed = true;
  installer.active = false;
  TEST_ASSERT_EQUAL(static_cast<int>(UpdateStatus::kUpdated), static_cast<int>(run().status));
  TEST_ASSERT_TRUE(*fs->get("/blocklist.bin") == newList);
  TEST_ASSERT_FALSE(fs->exists("/blocklist.old"));
  TEST_ASSERT_EQUAL(2, installer.calls);
}

static void test_successful_retry_replaces_only_backup() {
  fs->rename("/blocklist.bin", "/blocklist.old");
  http.next.body = newList;
  TEST_ASSERT_TRUE(run().success());
  TEST_ASSERT_TRUE(*fs->get("/blocklist.bin") == newList);
  TEST_ASSERT_FALSE(fs->exists("/blocklist.old"));
}

static void test_unconditional_304_is_not_success() {
  fs->remove("/blocklist.bin");
  http.next.status = 304;
  TEST_ASSERT_FALSE(run().success());
  TEST_ASSERT_FALSE(fs->exists("/blocklist.bin"));
}

static void test_etag_from_other_url_is_never_sent() {
  kv.setString(BlocklistUpdater::kEtagKey, "old");
  kv.setString(BlocklistUpdater::kEtagUrlKey, "https://other.example/list.bin");
  http.next.body = newList;
  TEST_ASSERT_TRUE(run().success());
  TEST_ASSERT_EQUAL_STRING("", http.requests[0].ifNoneMatch.c_str());
}

static void test_disk_list_without_active_index_is_reinstalled() {
  installer.active = false;
  kv.setString(BlocklistUpdater::kEtagKey, "old");
  kv.setString(BlocklistUpdater::kEtagUrlKey, kUrl);
  http.next.body = oldList;
  TEST_ASSERT_EQUAL(static_cast<int>(UpdateStatus::kUpdated), static_cast<int>(run().status));
  TEST_ASSERT_EQUAL(1, installer.calls);
  TEST_ASSERT_EQUAL_STRING("", http.requests[0].ifNoneMatch.c_str());
}

static void test_new_content_without_etag_clears_previous_validator() {
  kv.setString(BlocklistUpdater::kEtagKey, "old");
  http.next.body = newList;
  TEST_ASSERT_TRUE(run().success());
  char etag[32];
  TEST_ASSERT_FALSE(kv.getString(BlocklistUpdater::kEtagKey, etag, sizeof(etag)));
}

static void test_rejects_non_https_and_empty_urls() {
  BlocklistUpdater u(limits(), *fs, http, kv, installer, logger);
  TEST_ASSERT_EQUAL_STRING("no url", update::updateStatusName(u.update("").status));
  TEST_ASSERT_EQUAL_STRING("no url", update::updateStatusName(u.update("http://example.com/x.bin").status));
  TEST_ASSERT_EQUAL(0, http.requests.size());
}

static void test_manual_upload_install_and_rejection() {
  BlocklistUpdater u(limits(), *fs, http, kv, installer, logger);
  fs->put("/upload.tmp", newList);
  TEST_ASSERT_EQUAL_STRING("updated", update::updateStatusName(u.installFile("/upload.tmp").status));
  TEST_ASSERT_TRUE(*fs->get("/blocklist.bin") == newList);
  Bytes legacy(5000, 0);  // upstream 40-bit blob: rejected
  fs->put("/upload.tmp", legacy);
  TEST_ASSERT_EQUAL_STRING("invalid list", update::updateStatusName(u.installFile("/upload.tmp").status));
  TEST_ASSERT_FALSE(fs->exists("/upload.tmp"));
  TEST_ASSERT_TRUE(*fs->get("/blocklist.bin") == newList);
}

// ---- issue #34: both copies left on flash, with room for two lists but not three ----

static Bytes corrupted(Bytes b) {
  b[b.size() / 2] ^= 0x55;
  return b;
}

static void putBoth(const Bytes& live, const Bytes& old) {
  delete fs;
  fs = new MemFileSystem(2 * newList.size() + 4096);
  fs->put("/blocklist.bin", live);
  fs->put("/blocklist.old", old);
  TEST_ASSERT_TRUE(fs->freeBytes() < newList.size());
}

// What Dashboard::handleListUpload() does: free space, write the file, install it.
static update::UpdateReport uploadList(const Bytes& data) {
  BlocklistUpdater u(limits(), *fs, http, kv, installer, logger);
  u.reclaimSpace();
  {
    auto f = fs->open("/upload.tmp", hal::FileMode::kWrite);
    if (f->write(data.data(), data.size()) != data.size()) {
      update::UpdateReport r;
      r.status = UpdateStatus::kNoSpace;
      f.reset();
      fs->remove("/upload.tmp");
      return r;
    }
  }
  return u.installFile("/upload.tmp");
}

static void reclaim() {
  BlocklistUpdater(limits(), *fs, http, kv, installer, logger).reclaimSpace();
}

// Cuts the power after every file operation of `run`, and again after every operation of
// the boot recovery that follows: a valid list must come back each time.
static void assertSurvivesPowerCuts(const std::function<void()>& run) {
  int cuts = 0;
  const auto assertBoots = [](const MemFileSystem::Files& files) {
    MemFileSystem boot;
    boot.restore(files);
    const auto r = BlocklistUpdater::recover(boot, limits());
    TEST_ASSERT_TRUE(r.haveList);
    TEST_ASSERT_EQUAL(static_cast<int>(blocklist::FormatError::kNone),
                      static_cast<int>(blocklist::validateFile(boot, "/blocklist.bin", limits(), nullptr)));
    TEST_ASSERT_EQUAL(1, boot.files().size());  // no leftover takes up space
  };
  fs->onChange = [&] {
    cuts++;
    assertBoots(fs->files());
    MemFileSystem boot;
    boot.restore(fs->files());
    boot.onChange = [&] { assertBoots(boot.files()); };
    BlocklistUpdater::recover(boot, limits());
  };
  run();
  fs->onChange = nullptr;
  TEST_ASSERT_TRUE(cuts > 0);
}

static void test_upload_has_room_when_a_failed_install_left_a_backup() {
  putBoth(oldList, oldList);
  TEST_ASSERT_EQUAL_STRING("updated", update::updateStatusName(uploadList(newList).status));
  TEST_ASSERT_TRUE(*fs->get("/blocklist.bin") == newList);
  TEST_ASSERT_EQUAL(1, fs->files().size());
}

static void test_update_and_upload_have_room_when_live_is_invalid_and_backup_valid() {
  http.next.body = newList;
  putBoth(corrupted(newList), oldList);
  TEST_ASSERT_EQUAL_STRING("updated", update::updateStatusName(run().status));
  TEST_ASSERT_TRUE(*fs->get("/blocklist.bin") == newList);
  TEST_ASSERT_EQUAL(1, fs->files().size());

  putBoth(corrupted(newList), oldList);
  TEST_ASSERT_EQUAL_STRING("updated", update::updateStatusName(uploadList(newList).status));
  TEST_ASSERT_TRUE(*fs->get("/blocklist.bin") == newList);
  TEST_ASSERT_EQUAL(1, fs->files().size());
}

static void test_reclaim_removes_only_the_unneeded_copy() {
  putBoth(newList, oldList);  // live valid: the backup goes
  fs->put("/upload.tmp", Bytes(10, 1));
  fs->put("/blocklist.tmp", Bytes(10, 1));
  reclaim();
  TEST_ASSERT_EQUAL(1, fs->files().size());
  TEST_ASSERT_TRUE(*fs->get("/blocklist.bin") == newList);
  TEST_ASSERT_EQUAL(0, installer.prepared);  // the serving list isn't touched

  putBoth(corrupted(newList), oldList);  // live invalid: it goes, released first
  fs->onChange = [] { TEST_ASSERT_EQUAL(1, installer.prepared); };
  reclaim();
  TEST_ASSERT_EQUAL(1, fs->files().size());
  TEST_ASSERT_TRUE(*fs->get("/blocklist.old") == oldList);
  TEST_ASSERT_EQUAL(0, installer.calls);  // the list in memory keeps serving

  // Neither is a list: .old goes, or no download would ever have room again.
  putBoth(corrupted(newList), corrupted(oldList));
  reclaim();
  TEST_ASSERT_EQUAL(1, fs->files().size());
  TEST_ASSERT_TRUE(fs->exists("/blocklist.bin"));
  putBoth(corrupted(newList), corrupted(oldList));
  http.next.body = newList;
  TEST_ASSERT_EQUAL_STRING("updated", update::updateStatusName(run().status));

  delete fs;  // a single copy is never touched, valid or not
  fs = new MemFileSystem();
  fs->put("/blocklist.bin", corrupted(newList));
  reclaim();
  TEST_ASSERT_TRUE(fs->exists("/blocklist.bin"));
  fs->rename("/blocklist.bin", "/blocklist.old");
  reclaim();
  TEST_ASSERT_TRUE(fs->exists("/blocklist.old"));
}

static void test_reclaim_removes_nothing_after_a_read_error() {
  // Whichever file can't be opened, or stops returning data in the header, the payload
  // or just before its end: a read error is no proof of corruption.
  for (const char* path : {"/blocklist.bin", "/blocklist.old"}) {
    // For .old to be read at all, live must be invalid.
    const Bytes live = std::string(path) == "/blocklist.bin" ? newList : corrupted(newList);
    putBoth(live, oldList);
    fs->failReadPath = path;
    reclaim();
    TEST_ASSERT_EQUAL(2, fs->files().size());
    fs->failReadPath.clear();
    fs->shortReadPath = path;
    for (size_t at : {size_t{0}, size_t{10}, size_t{32}, size_t{100000}, oldList.size() - 4}) {
      fs->shortReadAt = at;
      reclaim();
      TEST_ASSERT_EQUAL(2, fs->files().size());
    }
  }
  TEST_ASSERT_EQUAL(0, installer.prepared);
}

static void test_failed_download_or_upload_after_reclaim_keeps_the_backup() {
  http.next.body = newList;
  http.next.truncateHalf = true;
  putBoth(corrupted(newList), oldList);
  TEST_ASSERT_FALSE(run().success());
  TEST_ASSERT_EQUAL(1, fs->files().size());
  TEST_ASSERT_TRUE(*fs->get("/blocklist.old") == oldList);
  TEST_ASSERT_TRUE(installer.serving);
  TEST_ASSERT_EQUAL(0, installer.calls);

  // An upload that breaks off: half a file, never installed. The next one cleans it up.
  reclaim();
  fs->put("/upload.tmp", Bytes(newList.begin(), newList.begin() + newList.size() / 2));
  const MemFileSystem::Files aborted = fs->files();
  TEST_ASSERT_TRUE(BlocklistUpdater::recover(*fs, limits()).restoredOld);
  TEST_ASSERT_EQUAL(1, fs->files().size());
  fs->restore(aborted);
  TEST_ASSERT_EQUAL_STRING("invalid list", update::updateStatusName(uploadList(Bytes(5000, 0)).status));
  TEST_ASSERT_TRUE(*fs->get("/blocklist.old") == oldList);
  fs->restore(aborted);
  http.next.truncateHalf = false;
  TEST_ASSERT_EQUAL_STRING("updated", update::updateStatusName(run().status));
  TEST_ASSERT_TRUE(*fs->get("/blocklist.bin") == newList);
  TEST_ASSERT_EQUAL(1, fs->files().size());
}

static void test_without_a_file_system_everything_fails_cleanly() {
  http.next.body = newList;
  fs->unmounted = true;
  const auto r = BlocklistUpdater::recover(*fs, limits());
  TEST_ASSERT_FALSE(r.haveList);
  reclaim();
  const auto u = run();  // reported as a failure, so the scheduler's capped retries apply
  TEST_ASSERT_FALSE(u.success());
  TEST_ASSERT_EQUAL_STRING("cannot write temp file", u.detail);
  BlocklistUpdater up(limits(), *fs, http, kv, installer, logger);
  TEST_ASSERT_FALSE(up.installFile("/upload.tmp").success());
  TEST_ASSERT_EQUAL(0, installer.calls);
  fs->unmounted = false;
  TEST_ASSERT_TRUE(*fs->get("/blocklist.bin") == oldList);
}

static void test_every_power_cut_leaves_a_recoverable_list() {
  const Bytes third = testbl::build(testbl::syntheticNames(1100, "third"));
  http.next.body = newList;
  for (const Bytes& live : {third, corrupted(third)}) {
    for (bool installs : {true, false}) {
      installer = RecordingInstaller{};
      installer.succeed = installs;
      putBoth(live, oldList);
      assertSurvivesPowerCuts([] { run(); });
      putBoth(live, oldList);
      assertSurvivesPowerCuts([] { uploadList(newList); });
    }
  }
}

static void test_reclaim_drops_the_validator_with_the_live_file() {
  // The ETag described the removed file: a 304 would keep an older .old list "up to date".
  putBoth(corrupted(newList), oldList);
  kv.setString(BlocklistUpdater::kEtagKey, "new");
  kv.setString(BlocklistUpdater::kEtagUrlKey, kUrl);
  http.next.error = hal::HttpError::kConnect;
  run();
  TEST_ASSERT_EQUAL_STRING("", http.requests[0].ifNoneMatch.c_str());
  char etag[8];
  TEST_ASSERT_FALSE(kv.getString(BlocklistUpdater::kEtagKey, etag, sizeof(etag)));
}

static void test_reclaim_serves_the_backup_if_nothing_else_does() {
  // A file-backed index (PSRAM short) lives in the file being removed.
  installer.fileBacked = true;
  putBoth(corrupted(newList), oldList);
  reclaim();
  TEST_ASSERT_TRUE(installer.serving);
  TEST_ASSERT_EQUAL_STRING("/blocklist.old", installer.lastPath.c_str());
  TEST_ASSERT_EQUAL_UINT32(1000, installer.lastCount);
}

static void test_failed_swap_serves_the_backup_if_nothing_else_does() {
  // Only .old is left and nothing can be renamed. A file-backed index was dropped for the swap.
  for (bool fileBacked : {true, false}) {
    installer = RecordingInstaller{};
    installer.fileBacked = fileBacked;
    putBoth(oldList, oldList);
    fs->remove("/blocklist.bin");
    fs->failRename = true;
    http.next.body = newList;
    TEST_ASSERT_EQUAL_STRING("filesystem error", update::updateStatusName(run().status));
    TEST_ASSERT_TRUE(installer.serving);
    TEST_ASSERT_TRUE(*fs->get("/blocklist.old") == oldList);
    // A list in memory goes on: it can be newer than the backup.
    TEST_ASSERT_EQUAL(fileBacked ? 1 : 0, installer.calls);
    if (fileBacked) TEST_ASSERT_EQUAL_STRING("/blocklist.old", installer.lastPath.c_str());
  }
}

static void test_failed_rollback_serves_what_is_on_flash() {
  // The new list can't be loaded, and putting the old one back fails as well.
  for (bool fileBacked : {true, false}) {
    for (bool removeFails : {true, false}) {
      installer = RecordingInstaller{};
      installer.fileBacked = fileBacked;
      installer.failNext = 1;
      putBoth(oldList, oldList);
      if (removeFails)
        fs->failRemovePath = "/blocklist.bin";
      else
        fs->failRenameFrom = {"/blocklist.old"};
      http.next.body = newList;
      TEST_ASSERT_EQUAL_STRING("install failed", update::updateStatusName(run().status));
      TEST_ASSERT_TRUE(installer.serving);
      TEST_ASSERT_EQUAL(fileBacked ? 2 : 1, installer.calls);
      if (fileBacked)
        TEST_ASSERT_EQUAL_STRING(removeFails ? "/blocklist.bin" : "/blocklist.old",
                                 installer.lastPath.c_str());
      TEST_ASSERT_TRUE(*fs->get("/blocklist.old") == oldList);
    }
  }
}

static void test_backup_that_serves_lookups_does_not_block_updates() {
  // The new list can't be loaded, twice, nor removed: .old answers, straight from flash.
  installer.fileBacked = true;
  installer.failNext = 2;
  putBoth(oldList, oldList);
  fs->failRemovePath = "/blocklist.bin";
  http.next.body = newList;
  TEST_ASSERT_EQUAL_STRING("install failed", update::updateStatusName(run().status));
  TEST_ASSERT_EQUAL_STRING("/blocklist.old", fs->openPath.c_str());
  // The next night nothing is wrong any more. The open .old must not keep its space.
  fs->failRemovePath.clear();
  TEST_ASSERT_TRUE(run().success());
  TEST_ASSERT_TRUE(installer.serving);
  TEST_ASSERT_TRUE(*fs->get("/blocklist.bin") == newList);
  TEST_ASSERT_FALSE(fs->exists("/blocklist.old"));
}

static void test_damaged_live_file_is_replaced_even_by_the_same_list_later() {
  // The list in memory is what the server has, so it answers "same content" to a damaged
  // file with an intact header. The night before had no network; one updater for both.
  for (bool upload : {false, true}) {
    installer = RecordingInstaller{};
    putBoth(corrupted(newList), corrupted(oldList));
    BlocklistUpdater u(limits(), *fs, http, kv, installer, logger);
    http.next = {};
    if (upload) {
      u.reclaimSpace();  // an upload that breaks off
    } else {
      http.next.error = hal::HttpError::kConnect;
      TEST_ASSERT_FALSE(u.update(kUrl).success());
    }
    http.next = {};
    http.next.body = newList;
    TEST_ASSERT_EQUAL_STRING("updated", update::updateStatusName(u.update(kUrl).status));
    TEST_ASSERT_TRUE(*fs->get("/blocklist.bin") == newList);
    TEST_ASSERT_EQUAL_STRING("unchanged", update::updateStatusName(u.update(kUrl).status));
  }
}

static void test_a_newer_list_in_memory_is_not_replaced_by_the_backup() {
  for (bool installFails : {true, false}) {
    installer = RecordingInstaller{};
    installer.failNext = installFails ? 1 : 0;
    putBoth(corrupted(newList), oldList);
    fs->remove("/blocklist.bin");
    if (!installFails) fs->failRenameFrom = {"/blocklist.tmp"};
    http.next.body = newList;
    TEST_ASSERT_FALSE(run().success());
    TEST_ASSERT_TRUE(*fs->get("/blocklist.bin") == oldList);  // for the next boot
    TEST_ASSERT_EQUAL(installFails ? 1 : 0, installer.calls);
  }
}

static void test_live_file_that_cannot_be_removed_keeps_the_backup() {
  putBoth(corrupted(newList), oldList);
  fs->failRemovePath = "/blocklist.bin";
  http.next.body = newList;
  TEST_ASSERT_EQUAL_STRING("not enough flash", update::updateStatusName(run().status));
  TEST_ASSERT_TRUE(*fs->get("/blocklist.old") == oldList);
}

static void test_boot_keeps_a_backup_it_could_not_read() {
  // After reclaimSpace() .old can be the only list: one read error at boot must not
  // delete it, and the next update must still go through.
  http.next.body = newList;
  for (bool brokenLive : {false, true}) {
    putBoth(corrupted(newList), oldList);
    if (!brokenLive) fs->remove("/blocklist.bin");
    fs->shortReadPath = "/blocklist.old";
    fs->shortReadAt = 100000;
    TEST_ASSERT_FALSE(BlocklistUpdater::recover(*fs, limits()).haveList);
    TEST_ASSERT_NOT_NULL(fs->get("/blocklist.old"));
    TEST_ASSERT_TRUE(*fs->get("/blocklist.old") == oldList);
    const MemFileSystem::Files kept = fs->files();
    TEST_ASSERT_EQUAL_STRING("updated", update::updateStatusName(run().status));
    fs->restore(kept);
    fs->shortReadPath.clear();
    TEST_ASSERT_TRUE(BlocklistUpdater::recover(*fs, limits()).restoredOld);
  }
}

static void test_boot_recovery_paths() {
  // (a) valid live list: stale temp/old files are cleaned up.
  fs->put("/blocklist.tmp", Bytes(10, 1));
  fs->put("/upload.tmp", Bytes(10, 1));
  fs->put("/blocklist.old", oldList);
  auto r = BlocklistUpdater::recover(*fs, limits());
  TEST_ASSERT_TRUE(r.haveList);
  TEST_ASSERT_FALSE(r.restoredOld);
  TEST_ASSERT_FALSE(fs->exists("/blocklist.tmp"));
  TEST_ASSERT_FALSE(fs->exists("/upload.tmp"));
  TEST_ASSERT_FALSE(fs->exists("/blocklist.old"));
  // (b) power lost mid-swap: live corrupt, old valid -> restore old.
  Bytes half(newList.begin(), newList.begin() + newList.size() / 2);
  fs->put("/blocklist.bin", half);
  fs->put("/blocklist.old", oldList);
  r = BlocklistUpdater::recover(*fs, limits());
  TEST_ASSERT_TRUE(r.haveList);
  TEST_ASSERT_TRUE(r.restoredOld);
  TEST_ASSERT_TRUE(*fs->get("/blocklist.bin") == oldList);
  // (c) live missing, old valid -> restore.
  fs->remove("/blocklist.bin");
  fs->put("/blocklist.old", oldList);
  r = BlocklistUpdater::recover(*fs, limits());
  TEST_ASSERT_TRUE(r.restoredOld);
  // (d) nothing usable -> no list (device fails open and downloads at once).
  fs->put("/blocklist.bin", half);
  r = BlocklistUpdater::recover(*fs, limits());
  TEST_ASSERT_FALSE(r.haveList);
  TEST_ASSERT_EQUAL_STRING("size does not match entry count", blocklist::formatErrorName(r.liveError));
}

static void test_a_stored_list_over_the_new_cap_still_loads() {
  // Review of the 900k cap (2026-11): the boot check of the list already on flash used
  // the download cap, so a board holding a 900k-1M list (valid before) booted with no
  // main list and kept re-downloading one it then refused. Lists already stored are
  // accepted up to maxStoredEntries; new downloads keep the lower cap.
  blocklist::Limits l = limits();
  l.maxEntries = 1100;        // the new, lower cap for downloads
  l.maxStoredEntries = 2000;  // the old one, for what is already on flash
  const Bytes big = testbl::build(testbl::syntheticNames(1500, "big"));
  fs->put("/blocklist.bin", big);
  auto r = BlocklistUpdater::recover(*fs, l);
  TEST_ASSERT_TRUE(r.haveList);
  TEST_ASSERT_EQUAL_UINT32(1500, r.header.count);
  // A download of the same size is refused; the stored list stays.
  http.next.body = big;
  http.next.etag = "\"e\"";
  BlocklistUpdater u(l, *fs, http, kv, installer, logger);
  const update::UpdateReport rep = u.update(kUrl);
  TEST_ASSERT_TRUE(rep.status != update::UpdateStatus::kUpdated);
  TEST_ASSERT_TRUE(*fs->get("/blocklist.bin") == big);
}

// GET /api/health's blocklist.lastResult: machine codes, also for results stored in
// NVS by older firmware ("<name>: detail").
static void test_update_status_codes_and_stored_results() {
  using update::UpdateStatus;
  TEST_ASSERT_EQUAL_STRING("ok", update::updateStatusCode(UpdateStatus::kUpdated));
  TEST_ASSERT_EQUAL_STRING("http_error", update::updateStatusCode(UpdateStatus::kHttpError));
  TEST_ASSERT_EQUAL_STRING("invalid_list", update::updateStatusCode(UpdateStatus::kInvalid));
  TEST_ASSERT_EQUAL_STRING("no_space", update::updateStatusCode(UpdateStatus::kNoSpace));
  const UpdateStatus all[] = {
      UpdateStatus::kUpdated,      UpdateStatus::kUnchanged, UpdateStatus::kNoUrl,
      UpdateStatus::kNetworkError, UpdateStatus::kHttpError, UpdateStatus::kInvalid,
      UpdateStatus::kNoSpace,      UpdateStatus::kFsError,   UpdateStatus::kInstallFailed};
  for (UpdateStatus st : all) {
    for (const char* p = update::updateStatusCode(st); *p; p++)
      TEST_ASSERT_TRUE((*p >= 'a' && *p <= 'z') || *p == '_');
    char stored[96];
    snprintf(stored, sizeof(stored), "%s: some detail 404", update::updateStatusName(st));
    UpdateStatus back = UpdateStatus::kNoUrl;
    TEST_ASSERT_TRUE(update::updateStatusFromResult(stored, back));
    TEST_ASSERT_TRUE(back == st);
    TEST_ASSERT_TRUE(update::updateStatusFromResult(update::updateStatusName(st), back));
    TEST_ASSERT_TRUE(back == st);
  }
  UpdateStatus x;
  TEST_ASSERT_FALSE(update::updateStatusFromResult("never", x));
  TEST_ASSERT_FALSE(update::updateStatusFromResult("updatedX", x));
  TEST_ASSERT_FALSE(update::updateStatusFromResult(nullptr, x));
  TEST_ASSERT_FALSE(update::updateStatusFromResult("", x));
}

// The first 40 bytes of files that tools/make_factory.sh and the build made (v0.10.0+, ESP32-S3).
static const uint8_t kAppHead[40] = {0xE9, 0x06, 0x02, 0x4F, 0x80, 0x5D, 0x37, 0x40, 0xEE, 0x00,
                                     0x00, 0x00, 0x09, 0x00, 0x00, 0x00, 0x00, 0xFF, 0xFF, 0x00,
                                     0x00, 0x00, 0x00, 0x01, 0x20, 0x00, 0x11, 0x3C, 0xAC, 0x8C,
                                     0x05, 0x00, 0x32, 0x54, 0xCD, 0xAB, 0x00, 0x00, 0x00, 0x00};
static const uint8_t kFactoryHead[40] = {0xE9, 0x03, 0x02, 0x4F, 0xB8, 0x88, 0x3C, 0x40, 0xEE, 0x00,
                                         0x00, 0x00, 0x09, 0x00, 0x00, 0x00, 0x00, 0xFF, 0xFF, 0x00,
                                         0x00, 0x00, 0x00, 0x01, 0x20, 0x28, 0xCE, 0x3F, 0xCC, 0x10,
                                         0x00, 0x00, 0x50, 0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00};

static int kindOf(const uint8_t* data, size_t len, size_t piece) {
  update::FirmwareHead h;
  for (size_t i = 0; i < len; i += piece) h.feed(data + i, len - i < piece ? len - i : piece);
  return static_cast<int>(h.kind());
}

static void test_firmware_and_factory_files_are_told_apart() {
  const int kFirmware = static_cast<int>(update::FileKind::kFirmware);
  const int kFactory = static_cast<int>(update::FileKind::kFactory);
  // In one block or in pieces of any size: the verdict is the same.
  for (size_t piece = 1; piece <= 40; piece++) {
    TEST_ASSERT_EQUAL(kFirmware, kindOf(kAppHead, 40, piece));
    TEST_ASSERT_EQUAL(kFactory, kindOf(kFactoryHead, 40, piece));
  }
  // A piece is judged before it is written, also the one that completes the head.
  update::FirmwareHead h;
  TEST_ASSERT_TRUE(h.feed(kFactoryHead, 35) == update::FileKind::kUnknown);
  TEST_ASSERT_TRUE(h.feed(kFactoryHead + 35, 1) == update::FileKind::kFactory);
  TEST_ASSERT_TRUE(h.feed(kAppHead, 40) == update::FileKind::kFactory);  // it stays that
}

static void test_a_file_that_is_too_short_or_no_image_is_no_firmware() {
  const int kUnknown = static_cast<int>(update::FileKind::kUnknown);
  const int kOther = static_cast<int>(update::FileKind::kOther);
  TEST_ASSERT_EQUAL(kUnknown, kindOf(kAppHead, 0, 1));
  TEST_ASSERT_EQUAL(kUnknown, kindOf(kAppHead, 35, 35));
  uint8_t f[40];
  memcpy(f, kAppHead, sizeof(f));
  f[12] = 5;  // ESP32-C3
  TEST_ASSERT_EQUAL(kOther, kindOf(f, 40, 40));
  f[12] = 9;
  f[13] = 1;  // the chip id has 16 bits
  TEST_ASSERT_EQUAL(kOther, kindOf(f, 40, 40));
  memcpy(f, kAppHead, sizeof(f));
  f[0] = 'B';
  TEST_ASSERT_EQUAL(kOther, kindOf(f, 40, 40));
}

static void test_a_firmware_upload_is_activated_only_when_all_of_it_is_there() {
  update::FirmwareUpload u;
  TEST_ASSERT_FALSE(u.ready());  // a request without a file
  TEST_ASSERT_TRUE(u.startFile());
  TEST_ASSERT_FALSE(u.ready());
  u.head.feed(kAppHead, 40);
  TEST_ASSERT_FALSE(u.ready());  // still arriving
  u.endFile();
  TEST_ASSERT_TRUE(u.ready());
  u = update::FirmwareUpload{};  // the client went away: the next request starts anew
  TEST_ASSERT_FALSE(u.ready());
  TEST_ASSERT_TRUE(u.startFile());
}

static void test_a_second_file_spoils_a_firmware_upload() {
  for (const bool firstComplete : {true, false}) {
    update::FirmwareUpload u;
    TEST_ASSERT_TRUE(u.startFile());
    u.head.feed(kAppHead, 40);
    if (firstComplete) u.endFile();
    TEST_ASSERT_FALSE(u.startFile());
    TEST_ASSERT_FALSE(u.ready());
    TEST_ASSERT_EQUAL(400, u.status());
    TEST_ASSERT_EQUAL_STRING("Send one file at a time. Nothing changed.", u.fault());
    u.endFile();  // of the second one
    TEST_ASSERT_FALSE(u.ready());
    TEST_ASSERT_FALSE(u.startFile());  // nor does a third one help
    TEST_ASSERT_FALSE(u.ready());
  }
}

static void test_a_refused_firmware_file_stays_refused() {
  update::FirmwareUpload u;
  TEST_ASSERT_TRUE(u.startFile());
  u.refuse(400, "first reason");
  u.refuse(507, "a later one");
  u.endFile();
  TEST_ASSERT_FALSE(u.ready());
  TEST_ASSERT_EQUAL_STRING("first reason", u.fault());
  TEST_ASSERT_EQUAL(400, u.status());
  // A file that was too short to judge.
  update::FirmwareUpload s;
  TEST_ASSERT_TRUE(s.startFile());
  s.head.feed(kAppHead, 35);
  s.endFile();
  TEST_ASSERT_FALSE(s.ready());
  TEST_ASSERT_EQUAL_STRING(update::notFirmwareText(update::FileKind::kUnknown), s.fault());
}

static void test_the_owner_is_told_which_file_to_choose() {
  const std::string factory = update::notFirmwareText(update::FileKind::kFactory);
  TEST_ASSERT_EQUAL(0, factory.find("This is the file for a new board. Choose firmware-esp32s3-"));
  for (const auto k : {update::FileKind::kOther, update::FileKind::kUnknown})
    TEST_ASSERT_EQUAL(0, std::string(update::notFirmwareText(k)).find("This file isn't an update"));
}

int main(int, char**) {
  UNITY_BEGIN();
  RUN_TEST(test_firmware_and_factory_files_are_told_apart);
  RUN_TEST(test_a_file_that_is_too_short_or_no_image_is_no_firmware);
  RUN_TEST(test_a_firmware_upload_is_activated_only_when_all_of_it_is_there);
  RUN_TEST(test_a_second_file_spoils_a_firmware_upload);
  RUN_TEST(test_a_refused_firmware_file_stays_refused);
  RUN_TEST(test_the_owner_is_told_which_file_to_choose);
  RUN_TEST(test_successful_update_swaps_file_installs_and_stores_etag);
  RUN_TEST(test_download_rests_between_flash_writes);
  RUN_TEST(test_reports_how_long_checking_and_loading_took);
  RUN_TEST(test_sends_if_none_match_and_handles_304);
  RUN_TEST(test_no_if_none_match_when_live_list_is_missing);
  RUN_TEST(test_corrupt_download_keeps_old_list);
  RUN_TEST(test_truncated_download_keeps_old_list);
  RUN_TEST(test_wrong_file_type_is_rejected_early);
  RUN_TEST(test_network_and_http_errors_keep_old_list);
  RUN_TEST(test_list_too_big_for_flash_is_refused);
  RUN_TEST(test_identical_content_without_etag_support_is_unchanged);
  RUN_TEST(test_rename_failure_restores_old_list_and_reloads_it);
  RUN_TEST(test_install_failure_is_reported);
  RUN_TEST(test_install_failure_without_previous_list_keeps_new_file);
  RUN_TEST(test_install_failure_with_corrupt_previous_list_keeps_new_file);
  RUN_TEST(test_retry_preserves_only_backup_when_rename_still_fails);
  RUN_TEST(test_retry_rolls_back_to_existing_backup_instead_of_corrupt_live);
  RUN_TEST(test_retry_preserves_backup_when_validation_has_io_error);
  RUN_TEST(test_failed_install_keeps_new_file_when_backup_cannot_be_read);
  RUN_TEST(test_retry_reclaims_backup_space_without_reboot);
  RUN_TEST(test_successful_retry_replaces_only_backup);
  RUN_TEST(test_unconditional_304_is_not_success);
  RUN_TEST(test_new_content_without_etag_clears_previous_validator);
  RUN_TEST(test_etag_from_other_url_is_never_sent);
  RUN_TEST(test_disk_list_without_active_index_is_reinstalled);
  RUN_TEST(test_rejects_non_https_and_empty_urls);
  RUN_TEST(test_manual_upload_install_and_rejection);
  RUN_TEST(test_upload_has_room_when_a_failed_install_left_a_backup);
  RUN_TEST(test_update_and_upload_have_room_when_live_is_invalid_and_backup_valid);
  RUN_TEST(test_reclaim_removes_only_the_unneeded_copy);
  RUN_TEST(test_reclaim_removes_nothing_after_a_read_error);
  RUN_TEST(test_failed_download_or_upload_after_reclaim_keeps_the_backup);
  RUN_TEST(test_without_a_file_system_everything_fails_cleanly);
  RUN_TEST(test_every_power_cut_leaves_a_recoverable_list);
  RUN_TEST(test_reclaim_drops_the_validator_with_the_live_file);
  RUN_TEST(test_reclaim_serves_the_backup_if_nothing_else_does);
  RUN_TEST(test_failed_swap_serves_the_backup_if_nothing_else_does);
  RUN_TEST(test_failed_rollback_serves_what_is_on_flash);
  RUN_TEST(test_backup_that_serves_lookups_does_not_block_updates);
  RUN_TEST(test_damaged_live_file_is_replaced_even_by_the_same_list_later);
  RUN_TEST(test_a_newer_list_in_memory_is_not_replaced_by_the_backup);
  RUN_TEST(test_live_file_that_cannot_be_removed_keeps_the_backup);
  RUN_TEST(test_boot_keeps_a_backup_it_could_not_read);
  RUN_TEST(test_boot_recovery_paths);
  RUN_TEST(test_a_stored_list_over_the_new_cap_still_loads);
  RUN_TEST(test_update_status_codes_and_stored_results);
  return UNITY_END();
}
