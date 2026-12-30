// Tests for lib/core/update/list_source: whether the live blocklist follows the URL or
// is an uploaded file, the order of requests, downloads and uploads, and restarts
// between any two NVS writes.

#include <unity.h>

#include <cstring>

#include "config/backup.h"
#include "fakes/fake_clock.h"
#include "fakes/mem_kv_store.h"
#include "update/list_source.h"

using update::ListSource;
using update::ListSourceState;

static MemKvStore kv;
static FakeClock fakeClock;

constexpr uint32_t kUrlList = 0xD0000001, kMyList = 0xFEDCBA98, kOtherList = 0x12345678;
static uint32_t onFlash;  // CRC of the live file

void setUp() {
  kv = MemKvStore{};
  fakeClock = FakeClock{};
  fakeClock.setSynced(true);
  fakeClock.setLocal(2026, 12, 30, 12, 0);
  onFlash = kUrlList;
}
void tearDown() {}

// The state a restart would load from the current NVS (with a valid list on flash).
static ListSourceState rebooted(bool haveList = true) {
  ListSourceState s(kv, fakeClock);
  s.setLiveCrc(haveList ? onFlash : 0);
  s.begin(haveList);
  return s;
}

// The swap: the new file is live, nothing recorded yet.
static void swapIn(ListSourceState& s, uint32_t crc) {
  onFlash = crc;
  s.setLiveCrc(crc);
}

static bool upload(ListSourceState& s, bool ok = true, uint32_t crc = kMyList) {
  const uint32_t t = s.ticket();
  if (!ok) return true;
  swapIn(s, crc);
  return s.uploadInstalled(t);
}

static void download(ListSourceState& s, bool ok = true) {
  const uint32_t t = s.ticket();
  if (ok) swapIn(s, kUrlList);
  s.downloadFinished(t, ok);
}

static void test_missing_or_unknown_key_means_url() {
  ListSourceState s = rebooted();
  TEST_ASSERT_FALSE(s.uploaded());
  TEST_ASSERT_FALSE(s.requested());
  TEST_ASSERT_EQUAL(0, kv.writes);              // an upgraded board writes nothing
  kv.setI64(ListSourceState::kKey, INT64_MAX);  // written by a newer firmware
  TEST_ASSERT_FALSE(rebooted().uploaded());
}

static void test_source_names() {
  TEST_ASSERT_EQUAL_STRING("url", update::listSourceName(ListSource::kUrl));
  TEST_ASSERT_EQUAL_STRING("uploaded", update::listSourceName(ListSource::kUploaded));
}

static void test_upload_is_kept_across_restarts() {
  ListSourceState s = rebooted();
  upload(s);
  TEST_ASSERT_TRUE(s.uploaded());
  TEST_ASSERT_FALSE(s.requested());
  TEST_ASSERT_TRUE(rebooted().uploaded());
  TEST_ASSERT_FALSE(rebooted().requested());
}

static void test_failed_upload_changes_nothing() {
  ListSourceState s = rebooted();
  s.requestUpdate();
  upload(s, false);
  TEST_ASSERT_FALSE(s.uploaded());
  TEST_ASSERT_TRUE(s.requested());  // the request still runs
  download(s);
  upload(s);
  upload(s, false);
  TEST_ASSERT_TRUE(s.uploaded());  // and an earlier upload is still kept
  TEST_ASSERT_TRUE(rebooted().uploaded());
}

static void test_request_switches_to_url_at_once() {
  ListSourceState s = rebooted();
  upload(s);
  s.requestUpdate();
  TEST_ASSERT_FALSE(s.uploaded());  // before any download
  TEST_ASSERT_TRUE(s.requested());
  download(s);
  TEST_ASSERT_FALSE(s.uploaded());
  TEST_ASSERT_FALSE(s.requested());
  TEST_ASSERT_FALSE(rebooted().requested());
}

static void test_request_survives_a_restart_until_a_download_succeeds() {
  ListSourceState s = rebooted();
  upload(s);
  s.requestUpdate();
  TEST_ASSERT_FALSE(rebooted().uploaded());
  TEST_ASSERT_TRUE(rebooted().requested());  // restart before the download
  download(s, false);
  TEST_ASSERT_FALSE(s.requested());  // the scheduler's hourly retry takes over
  TEST_ASSERT_TRUE(rebooted().requested());
  download(s, true);  // a retry
  TEST_ASSERT_FALSE(rebooted().requested());
}

static void test_request_during_a_download_runs_afterwards() {
  ListSourceState s = rebooted();
  s.requestUpdate();
  const uint32_t t = s.ticket();  // the download starts
  s.requestUpdate();
  s.downloadFinished(t, true);
  TEST_ASSERT_TRUE(s.requested());
  TEST_ASSERT_TRUE(rebooted().requested());
  download(s);
  TEST_ASSERT_FALSE(s.requested());
}

static void test_upload_drops_older_requests() {
  ListSourceState s = rebooted();
  s.requestUpdate();  // not started yet when the file arrives
  upload(s);
  TEST_ASSERT_TRUE(s.uploaded());
  TEST_ASSERT_FALSE(s.requested());
  TEST_ASSERT_FALSE(rebooted().requested());
}

static void test_upload_after_a_download_drops_its_request() {
  ListSourceState s = rebooted();
  const uint32_t scheduled = s.ticket();  // the 02:00 download starts
  s.requestUpdate();                      // pressed while it runs
  s.downloadFinished(scheduled, true);
  TEST_ASSERT_TRUE(s.requested());
  const uint32_t file = s.ticket();  // before that request is served, a file has arrived
  swapIn(s, kMyList);
  s.uploadInstalled(file);
  TEST_ASSERT_TRUE(s.uploaded());
  TEST_ASSERT_FALSE(s.requested());
  TEST_ASSERT_TRUE(rebooted().uploaded());
}

static void test_request_during_an_upload_wins_over_it() {
  ListSourceState s = rebooted();
  const uint32_t file = s.ticket();
  s.requestUpdate();  // newer than the file
  s.uploadInstalled(file);
  TEST_ASSERT_FALSE(s.uploaded());
  TEST_ASSERT_TRUE(s.requested());
  TEST_ASSERT_TRUE(rebooted().requested());
}

// BlocklistManager locks updates out for a whole upload, so no download can finish in
// between. If one did, the upload would be installed over it: the request must run again.
static void test_newer_request_served_before_the_upload_runs_again() {
  ListSourceState s = rebooted();
  const uint32_t file = s.ticket();
  s.requestUpdate();
  download(s);
  s.uploadInstalled(file);
  TEST_ASSERT_FALSE(s.uploaded());
  TEST_ASSERT_TRUE(s.requested());
  TEST_ASSERT_TRUE(rebooted().requested());
}

static void test_boot_without_a_list_returns_to_the_url() {
  ListSourceState s = rebooted();
  upload(s);
  ListSourceState b = rebooted(false);
  TEST_ASSERT_FALSE(b.uploaded());
  TEST_ASSERT_TRUE(b.requested());
  // Restarting again before the download doesn't bring "uploaded" back.
  TEST_ASSERT_FALSE(rebooted().uploaded());
  TEST_ASSERT_TRUE(rebooted().requested());
  kv = MemKvStore{};
  TEST_ASSERT_TRUE(rebooted(false).requested());  // first boot
}

static void test_a_failed_nvs_write_is_reported_and_retried() {
  ListSourceState s = rebooted();
  kv.failWrites = true;
  TEST_ASSERT_FALSE(upload(s));
  TEST_ASSERT_TRUE(s.uploaded());  // kept at least until the next restart
  kv.failWrites = false;
  TEST_ASSERT_TRUE(upload(s));
  TEST_ASSERT_TRUE(rebooted().uploaded());
}

// "uploaded" belongs to one file: if another list is live after a restart, the URL is
// followed again, on the normal schedule.
static void test_uploaded_only_while_that_file_is_live() {
  ListSourceState s = rebooted();
  upload(s);
  onFlash = kUrlList;  // older firmware (downgrade, OTA rollback) replaced the list
  ListSourceState b = rebooted();
  TEST_ASSERT_FALSE(b.uploaded());
  TEST_ASSERT_FALSE(b.requested());  // a valid list is live: no forced download
  onFlash = kMyList;                 // settled: the old record is gone
  TEST_ASSERT_FALSE(rebooted().uploaded());
}

// Before an upload, a damaged live file can be replaced by its backup, or be lost
// (BlocklistUpdater::reclaimSpace()). The upload itself may then never arrive.
static void test_another_list_live_before_an_upload_ends_uploaded() {
  ListSourceState s = rebooted();
  upload(s);
  const size_t writes = kv.writes;
  TEST_ASSERT_TRUE(s.liveListChecked());
  TEST_ASSERT_TRUE(s.uploaded());  // its own list is still live
  TEST_ASSERT_EQUAL(writes, kv.writes);
  swapIn(s, kOtherList);
  TEST_ASSERT_TRUE(s.uploaded());  // setLiveCrc() alone never decides: it also runs mid-swap
  TEST_ASSERT_TRUE(s.liveListChecked());
  TEST_ASSERT_FALSE(s.uploaded());
  TEST_ASSERT_FALSE(s.requested());  // a list is live: the normal schedule
  TEST_ASSERT_FALSE(rebooted().uploaded());
  // The upload does arrive: uploaded again.
  upload(s);
  TEST_ASSERT_TRUE(s.uploaded());
  TEST_ASSERT_TRUE(rebooted().uploaded());
  // No list at all.
  s.setLiveCrc(0);
  TEST_ASSERT_TRUE(s.liveListChecked());
  TEST_ASSERT_FALSE(s.uploaded());
}

// An upload that fails after the swap puts the backup back: that can be a list from before
// the uploaded one. The check at the end of the upload notices.
static void test_backup_live_after_a_failed_upload_ends_uploaded() {
  ListSourceState s = rebooted();
  upload(s);
  TEST_ASSERT_TRUE(s.liveListChecked());  // beginUpload(): its own list is live
  swapIn(s, kOtherList);                  // the new file, which then can't be loaded
  swapIn(s, kUrlList);                    // the backup; uploadInstalled() is never called
  kv.failWrites = true;
  TEST_ASSERT_FALSE(s.liveListChecked());  // endUpload(): warns, and in effect anyway
  TEST_ASSERT_FALSE(s.uploaded());
  TEST_ASSERT_FALSE(s.requested());  // a list is live: the normal schedule
  kv.failWrites = false;
  TEST_ASSERT_FALSE(rebooted().uploaded());
}

// After a successful upload the same check changes and writes nothing.
static void test_check_after_a_successful_upload_keeps_uploaded() {
  ListSourceState s = rebooted();
  TEST_ASSERT_TRUE(upload(s));
  const size_t writes = kv.writes;
  TEST_ASSERT_TRUE(s.liveListChecked());
  TEST_ASSERT_TRUE(s.uploaded());
  TEST_ASSERT_EQUAL(writes, kv.writes);
}

static void test_live_list_check_leaves_the_url_and_requests_alone() {
  ListSourceState s = rebooted();
  s.setLiveCrc(kOtherList);
  TEST_ASSERT_TRUE(s.liveListChecked());
  TEST_ASSERT_EQUAL(0, kv.writes);
  s.requestUpdate();
  TEST_ASSERT_TRUE(s.liveListChecked());
  TEST_ASSERT_TRUE(s.requested());
  TEST_ASSERT_TRUE(rebooted().requested());
}

// The check compares with the uploaded list itself, not with what NVS could store.
static void test_live_list_check_when_nvs_fails() {
  ListSourceState s = rebooted();
  kv.failWrites = true;
  TEST_ASSERT_FALSE(upload(s));
  TEST_ASSERT_TRUE(s.liveListChecked());
  TEST_ASSERT_TRUE(s.uploaded());
  kv.failWrites = false;
  upload(s);
  kv.failWrites = true;
  swapIn(s, kOtherList);
  TEST_ASSERT_FALSE(s.liveListChecked());  // reported, and in effect
  TEST_ASSERT_FALSE(s.uploaded());
}

static void test_failed_write_after_update_now_heals_at_the_next_boot() {
  ListSourceState s = rebooted();
  upload(s);
  kv.failWrites = true;
  TEST_ASSERT_FALSE(s.requestUpdate());
  TEST_ASSERT_TRUE(rebooted().uploaded());  // not downloaded yet: the upload is still live
  swapIn(s, kUrlList);
  TEST_ASSERT_FALSE(s.downloadFinished(s.ticket(), true));
  kv.failWrites = false;
  TEST_ASSERT_FALSE(rebooted().uploaded());
}

// A second upload over the first: power lost before the swap, after it, after the record.
static void test_power_loss_while_replacing_an_uploaded_list() {
  ListSourceState s = rebooted();
  upload(s);
  const uint32_t t = s.ticket();
  TEST_ASSERT_TRUE(rebooted().uploaded());
  const MemKvStore before = kv;
  swapIn(s, kOtherList);
  TEST_ASSERT_FALSE(rebooted().uploaded());  // never confirmed: like a first upload cut here
  TEST_ASSERT_FALSE(rebooted().requested());
  kv = before;
  s.uploadInstalled(t);
  TEST_ASSERT_TRUE(rebooted().uploaded());
}

// Update now after an upload: a restart after every step.
static void test_power_loss_during_update_now() {
  ListSourceState s = rebooted();
  upload(s);
  s.requestUpdate();
  TEST_ASSERT_TRUE(rebooted().requested());
  const uint32_t t = s.ticket();
  swapIn(s, kUrlList);
  TEST_ASSERT_TRUE(rebooted().requested());  // repeats the download
  TEST_ASSERT_FALSE(rebooted().uploaded());
  s.downloadFinished(t, true);
  TEST_ASSERT_FALSE(rebooted().requested());
  TEST_ASSERT_FALSE(rebooted().uploaded());
}

static void test_time_of_leaving_an_uploaded_list() {
  ListSourceState s = rebooted();
  s.requestUpdate();
  TEST_ASSERT_EQUAL_INT64(0, s.leftUploadAt());  // was on the URL anyway
  upload(s);
  TEST_ASSERT_EQUAL_INT64(0, s.leftUploadAt());
  const int64_t left = fakeClock.unixTime();
  s.requestUpdate();
  TEST_ASSERT_EQUAL_INT64(left, s.leftUploadAt());
  fakeClock.advanceSeconds(7200);
  download(s, false);
  s.requestUpdate();  // asking again doesn't restart the 48 h
  TEST_ASSERT_EQUAL_INT64(left, s.leftUploadAt());
  TEST_ASSERT_EQUAL_INT64(left, rebooted().leftUploadAt());  // nor does a restart
  download(s);
  TEST_ASSERT_EQUAL_INT64(0, s.leftUploadAt());
  TEST_ASSERT_EQUAL_INT64(0, rebooted().leftUploadAt());
  upload(s);
  fakeClock.setSynced(false);
  s.requestUpdate();
  TEST_ASSERT_EQUAL_INT64(0, s.leftUploadAt());  // no time: the normal rule applies
}

static void test_scheduled_downloads_do_not_write_the_source() {
  ListSourceState s = rebooted();
  for (int day = 0; day < 5; day++) download(s, day % 2 == 0);
  TEST_ASSERT_EQUAL(0, kv.writes);
}

// BlocklistManager::setUrl(): URL first, then the source. Power lost between the two
// keeps the uploaded list; it never fetches the previous URL over it.
static void test_power_loss_while_saving_a_new_url() {
  const config::BlocklistUrlKeys keys{"bl_url", "bl_etag"};
  const char* def = "https://example.org/default.bin";
  const char* next = "https://example.org/mine.bin";
  for (size_t cut = 0; cut <= 2; cut++) {
    kv = MemKvStore{};
    ListSourceState s = rebooted();
    upload(s);
    kv.failAfter = kv.writes + cut;
    config::saveBlocklistUrl(kv, keys, def, next, strlen(next), def);
    s.requestUpdate();
    kv.failAfter = SIZE_MAX;
    char url[200];
    config::loadBlocklistUrl(kv, keys, def, url, sizeof(url));
    ListSourceState b = rebooted();
    TEST_ASSERT_EQUAL_STRING(cut >= 1 ? next : def, url);
    TEST_ASSERT_EQUAL(cut < 2, b.uploaded());
    TEST_ASSERT_EQUAL(cut == 2, b.requested());
  }
}

int main(int, char**) {
  UNITY_BEGIN();
  RUN_TEST(test_missing_or_unknown_key_means_url);
  RUN_TEST(test_source_names);
  RUN_TEST(test_upload_is_kept_across_restarts);
  RUN_TEST(test_failed_upload_changes_nothing);
  RUN_TEST(test_request_switches_to_url_at_once);
  RUN_TEST(test_request_survives_a_restart_until_a_download_succeeds);
  RUN_TEST(test_request_during_a_download_runs_afterwards);
  RUN_TEST(test_upload_drops_older_requests);
  RUN_TEST(test_upload_after_a_download_drops_its_request);
  RUN_TEST(test_request_during_an_upload_wins_over_it);
  RUN_TEST(test_newer_request_served_before_the_upload_runs_again);
  RUN_TEST(test_boot_without_a_list_returns_to_the_url);
  RUN_TEST(test_a_failed_nvs_write_is_reported_and_retried);
  RUN_TEST(test_uploaded_only_while_that_file_is_live);
  RUN_TEST(test_another_list_live_before_an_upload_ends_uploaded);
  RUN_TEST(test_live_list_check_leaves_the_url_and_requests_alone);
  RUN_TEST(test_backup_live_after_a_failed_upload_ends_uploaded);
  RUN_TEST(test_check_after_a_successful_upload_keeps_uploaded);
  RUN_TEST(test_live_list_check_when_nvs_fails);
  RUN_TEST(test_failed_write_after_update_now_heals_at_the_next_boot);
  RUN_TEST(test_power_loss_while_replacing_an_uploaded_list);
  RUN_TEST(test_power_loss_during_update_now);
  RUN_TEST(test_time_of_leaving_an_uploaded_list);
  RUN_TEST(test_scheduled_downloads_do_not_write_the_source);
  RUN_TEST(test_power_loss_while_saving_a_new_url);
  return UNITY_END();
}
