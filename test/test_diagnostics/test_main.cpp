#include <unity.h>

#include <cstring>
#include <string>

#include "diag/history.h"
#include "fakes/mem_kv_store.h"
#include "util/json.h"

using diag::DiagnosticHistory;
using diag::DiagnosticSample;
using diag::ResetCause;
using diag::RestartInfo;

void setUp() {}
void tearDown() {}

static void test_missing_and_invalid_history() {
  MemKvStore kv;
  DiagnosticHistory h;
  h.beginBoot(1, {});
  h.load(kv);
  TEST_ASSERT_EQUAL_UINT32(0, h.count);
  TEST_ASSERT_EQUAL_UINT32(diag::kUnknownHeap, h.lifetimeHeapMin);
  const uint8_t shortBlob[] = {1, 2, 3};
  TEST_ASSERT_TRUE(kv.setBlob(diag::kDiagnosticKey, shortBlob, sizeof(shortBlob)));
  h.load(kv);
  TEST_ASSERT_EQUAL_UINT32(0, h.count);
  h.count = diag::kDiagnosticBoots + 1;
  TEST_ASSERT_TRUE(h.save(kv));
  h.load(kv);
  TEST_ASSERT_EQUAL_UINT32(0, h.count);
  h.beginBoot(2, {});
  memset(h.boots[0].restartNote, 'x', sizeof(h.boots[0].restartNote));
  TEST_ASSERT_TRUE(h.save(kv));
  h.load(kv);
  TEST_ASSERT_EQUAL_UINT32(0, h.count);
  h.beginBoot(3, {});
  h.boots[0].resetCause = UINT32_MAX;
  TEST_ASSERT_TRUE(h.save(kv));
  h.load(kv);
  TEST_ASSERT_EQUAL_UINT32(0, h.count);
}

static void test_samples_are_absolute_and_low_water_marks_never_rise() {
  DiagnosticHistory h;
  DiagnosticSample s;
  TEST_ASSERT_FALSE(h.sample(s));  // not yet begun
  h.beginBoot(1, {});
  TEST_ASSERT_FALSE(h.sample(s));
  s.wifiDisconnects = 4;
  s.wifiReason = 201;
  s.upstreamFailures = 12;
  s.blocklistFailures = 2;
  s.blocklistFailure = "http_error";
  s.heapMin = 32000;
  s.psramMin = 2000000;
  TEST_ASSERT_TRUE(h.sample(s));
  TEST_ASSERT_FALSE(h.sample(s));  // repeated dashboard/maintenance sampling
  TEST_ASSERT_EQUAL_UINT32(4, h.boots[0].wifiDisconnects);
  TEST_ASSERT_EQUAL_UINT32(201, h.boots[0].wifiReason);
  TEST_ASSERT_EQUAL_UINT32(12, h.boots[0].upstreamFailures);
  TEST_ASSERT_EQUAL_UINT32(2, h.boots[0].blocklistFailures);
  TEST_ASSERT_EQUAL_STRING("http_error", h.boots[0].blocklistFailure);
  TEST_ASSERT_EQUAL_UINT32(32000, h.lifetimeHeapMin);
  TEST_ASSERT_EQUAL_UINT32(2000000, h.lifetimePsramMin);
  TEST_ASSERT_FALSE(h.sample(DiagnosticSample{}));  // an older/empty sample cannot erase data
  s.heapMin = 31000;
  s.psramMin = 2100000;
  s.wifiDisconnects++;
  s.wifiReason = 202;
  s.blocklistFailures++;
  s.blocklistFailure = "no_space";
  TEST_ASSERT_TRUE(h.sample(s));
  TEST_ASSERT_EQUAL_UINT32(5, h.boots[0].wifiDisconnects);
  TEST_ASSERT_EQUAL_UINT32(202, h.boots[0].wifiReason);
  TEST_ASSERT_EQUAL_STRING("no_space", h.boots[0].blocklistFailure);
  TEST_ASSERT_EQUAL_UINT32(31000, h.lifetimeHeapMin);
  TEST_ASSERT_EQUAL_UINT32(2000000, h.lifetimePsramMin);
}

static void test_persistence_restart_and_eviction() {
  MemKvStore kv;
  DiagnosticHistory h;
  RestartInfo restart;
  restart.cause = ResetCause::kSoftware;
  snprintf(restart.note, sizeof(restart.note), "Reboot button (dashboard)");
  h.beginBoot(42, restart);
  DiagnosticSample s;
  s.wifiDisconnects = 5;
  s.heapMin = 0;  // a real zero must not be interpreted as unknown
  s.psramMin = 50;
  h.sample(s);
  TEST_ASSERT_TRUE(h.save(kv));
  DiagnosticHistory restored;
  restored.load(kv);
  TEST_ASSERT_EQUAL_UINT32(1, restored.count);
  TEST_ASSERT_EQUAL_UINT32(42, restored.boots[0].boot);
  TEST_ASSERT_EQUAL_STRING("Reboot button (dashboard)", restored.boots[0].restartNote);
  restart.cause = ResetCause::kBrownout;
  restored.beginBoot(43, restart);
  TEST_ASSERT_EQUAL_UINT32(2, restored.count);
  TEST_ASSERT_EQUAL_STRING("", restored.boots[0].restartNote);
  TEST_ASSERT_EQUAL_UINT32(static_cast<uint32_t>(ResetCause::kBrownout), restored.boots[0].resetCause);
  TEST_ASSERT_EQUAL_UINT32(0, restored.boots[0].wifiDisconnects);
  TEST_ASSERT_EQUAL_UINT32(5, restored.boots[1].wifiDisconnects);
  TEST_ASSERT_EQUAL_UINT32(diag::kUnknownHeap, restored.boots[0].heapMin);
  for (uint32_t i = 44; i <= 55; ++i) restored.beginBoot(i, {});
  TEST_ASSERT_EQUAL_UINT32(diag::kDiagnosticBoots, restored.count);
  TEST_ASSERT_EQUAL_UINT32(55, restored.boots[0].boot);
  TEST_ASSERT_EQUAL_UINT32(48, restored.boots[7].boot);
  TEST_ASSERT_EQUAL_UINT32(0, restored.lifetimeHeapMin);
  TEST_ASSERT_EQUAL_UINT32(50, restored.lifetimePsramMin);
}

static void test_failed_checkpoint_preserves_previous_data() {
  MemKvStore kv;
  DiagnosticHistory h;
  h.beginBoot(1, {});
  TEST_ASSERT_TRUE(h.save(kv));
  DiagnosticSample s;
  s.heapMin = 20000;
  h.sample(s);
  kv.failWrites = true;
  TEST_ASSERT_FALSE(h.save(kv));
  DiagnosticHistory restored;
  restored.load(kv);
  TEST_ASSERT_EQUAL_UINT32(diag::kUnknownHeap, restored.boots[0].heapMin);
  TEST_ASSERT_EQUAL_UINT32(20000, h.boots[0].heapMin);
  kv.failWrites = false;
  TEST_ASSERT_TRUE(h.save(kv));
  restored.load(kv);
  TEST_ASSERT_EQUAL_UINT32(20000, restored.boots[0].heapMin);
}

static void test_checkpoint_schedule_and_rollover() {
  diag::DiagnosticCheckpoint schedule;
  TEST_ASSERT_FALSE(schedule.due(59999, true));
  TEST_ASSERT_FALSE(schedule.due(60000, false));
  TEST_ASSERT_TRUE(schedule.due(60000, true));
  schedule.attempted(60000);
  TEST_ASSERT_FALSE(schedule.due(60000 + diag::kDiagnosticCheckpointMs - 1, true));
  TEST_ASSERT_TRUE(schedule.due(60000 + diag::kDiagnosticCheckpointMs, true));
  schedule.attempted(UINT32_MAX - 100);
  TEST_ASSERT_FALSE(schedule.due(100, true));
  TEST_ASSERT_TRUE(schedule.due(diag::kDiagnosticCheckpointMs, true));
}

struct Buffer {
  std::string text;
  size_t limit = 4096;
  size_t length() const { return text.size(); }
  bool reserve(size_t n) { return n <= limit; }
  bool concat(const char* s, size_t n) {
    if (text.size() + n > limit) return false;
    text.append(s, n);
    return true;
  }
};

static void test_report_is_bounded_valid_json_and_escapes_notes() {
  DiagnosticHistory h;
  RestartInfo restart;
  restart.cause = ResetCause::kSoftware;
  snprintf(restart.note, sizeof(restart.note), "note \"quotes\"\n");
  for (uint32_t i = 1; i <= diag::kDiagnosticBoots; ++i) {
    h.beginBoot(i, restart);
    DiagnosticSample s;
    s.wifiDisconnects = UINT32_MAX;
    s.upstreamFailures = UINT32_MAX;
    s.blocklistFailures = UINT32_MAX;
    s.blocklistFailure = "install_failed";
    h.sample(s);
  }
  Buffer b;
  util::CompactJson<Buffer> j(b, 3072);
  diag::writeDiagnosticHistory(j, h, false);
  TEST_ASSERT_TRUE(j.ok());
  TEST_ASSERT_NOT_NULL(strstr(b.text.c_str(), "\"checkpointOk\":false"));
  TEST_ASSERT_NOT_NULL(strstr(b.text.c_str(), "\"restartNote\":\"note \\\"quotes\\\"\\n\""));
  TEST_ASSERT_NOT_NULL(strstr(b.text.c_str(), "\"lifetimeHeapMin\":null"));
  TEST_ASSERT_NOT_NULL(strstr(b.text.c_str(), "\"wifiDisconnects\":4294967295"));
  util::JsonReader r(b.text.c_str(), b.text.size());
  TEST_ASSERT_TRUE(r.skipValue());
  TEST_ASSERT_TRUE(r.atEnd());
  Buffer small;
  small.limit = 8;
  util::CompactJson<Buffer> limited(small, 4);
  diag::writeDiagnosticHistory(limited, h, true);
  TEST_ASSERT_FALSE(limited.ok());
}

int main() {
  UNITY_BEGIN();
  RUN_TEST(test_missing_and_invalid_history);
  RUN_TEST(test_samples_are_absolute_and_low_water_marks_never_rise);
  RUN_TEST(test_persistence_restart_and_eviction);
  RUN_TEST(test_failed_checkpoint_preserves_previous_data);
  RUN_TEST(test_checkpoint_schedule_and_rollover);
  RUN_TEST(test_report_is_bounded_valid_json_and_escapes_notes);
  return UNITY_END();
}
