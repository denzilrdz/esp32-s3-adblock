// Tests for lib/core/diag: naming the restart cause, formatting the crash record that
// the dashboard shows and that gets decoded with addr2line, and the software watchdog
// (LivenessMonitor) that backs up the hardware one.

#include <unity.h>

#include <atomic>
#include <cstring>
#include <initializer_list>
#include <thread>

#include "diag/hung_start.h"
#include "diag/liveness.h"
#include "diag/ota_health.h"
#include "diag/restart.h"
#include "fakes/fake_clock.h"

using diag::ResetCause;

void setUp() {}
void tearDown() {}

static void test_reset_cause_follows_idf_order() {
  // esp_reset_reason_t: ESP_RST_UNKNOWN = 0 ... ESP_RST_CPU_LOCKUP = 15.
  TEST_ASSERT_TRUE(diag::resetCauseFromIdf(1) == ResetCause::kPowerOn);
  TEST_ASSERT_TRUE(diag::resetCauseFromIdf(3) == ResetCause::kSoftware);
  TEST_ASSERT_TRUE(diag::resetCauseFromIdf(4) == ResetCause::kPanic);
  TEST_ASSERT_TRUE(diag::resetCauseFromIdf(6) == ResetCause::kTaskWatchdog);
  TEST_ASSERT_TRUE(diag::resetCauseFromIdf(9) == ResetCause::kBrownout);
  TEST_ASSERT_TRUE(diag::resetCauseFromIdf(15) == ResetCause::kCpuLockup);
  TEST_ASSERT_TRUE(diag::resetCauseFromIdf(16) == ResetCause::kUnknown);  // newer IDF value
  TEST_ASSERT_TRUE(diag::resetCauseFromIdf(-1) == ResetCause::kUnknown);
  for (int i = 0; i <= 16; i++) TEST_ASSERT_TRUE(*diag::resetCauseName(diag::resetCauseFromIdf(i)));
}

static void test_only_panics_and_watchdogs_count_as_crashes() {
  TEST_ASSERT_TRUE(diag::isCrash(ResetCause::kPanic));
  TEST_ASSERT_TRUE(diag::isCrash(ResetCause::kTaskWatchdog));
  TEST_ASSERT_TRUE(diag::isCrash(ResetCause::kInterruptWatchdog));
  TEST_ASSERT_TRUE(diag::isCrash(ResetCause::kOtherWatchdog));
  TEST_ASSERT_TRUE(diag::isCrash(ResetCause::kCpuLockup));
  TEST_ASSERT_FALSE(diag::isCrash(ResetCause::kPowerOn));
  TEST_ASSERT_FALSE(diag::isCrash(ResetCause::kSoftware));
  TEST_ASSERT_FALSE(diag::isCrash(ResetCause::kBrownout));
}

static diag::CrashRecord sampleCrash() {
  diag::CrashRecord c;
  c.present = true;
  strcpy(c.task, "dns_up");
  strcpy(c.reason, "Task watchdog got triggered");
  c.pc = 0x4200abcd;
  c.backtrace[0] = 0x4200abcd;  // ESP-IDF puts the pc first
  c.backtrace[1] = 0x42001234;
  c.backtrace[2] = 0x40380f00;
  c.depth = 3;
  return c;
}

static void test_backtrace_is_ready_for_addr2line() {
  char out[200];
  const diag::CrashRecord c = sampleCrash();
  const size_t n = diag::formatBacktrace(c, out, sizeof(out));
  TEST_ASSERT_EQUAL_STRING("0x4200abcd 0x42001234 0x40380f00", out);
  TEST_ASSERT_EQUAL(strlen(out), n);

  char small[24];  // room for two addresses: never a cut-off one
  diag::formatBacktrace(c, small, sizeof(small));
  TEST_ASSERT_EQUAL_STRING("0x4200abcd 0x42001234", small);

  diag::CrashRecord deep = c;
  deep.depth = 200;  // corrupt depth must not read past the array
  diag::formatBacktrace(deep, out, sizeof(out));
  TEST_ASSERT_TRUE(strlen(out) <= 16 * 11);

  diag::CrashRecord none;
  TEST_ASSERT_EQUAL(0, diag::formatBacktrace(none, out, sizeof(out)));
  TEST_ASSERT_EQUAL_STRING("", out);
}

static void test_describe_restart() {
  char out[160];
  diag::RestartInfo info;
  info.cause = ResetCause::kPowerOn;
  diag::describe(info, out, sizeof(out));
  TEST_ASSERT_EQUAL_STRING("power on", out);

  info.cause = ResetCause::kSoftware;
  strcpy(info.note, "Wi-Fi down for 10 min");
  diag::describe(info, out, sizeof(out));
  TEST_ASSERT_EQUAL_STRING("restarted by the firmware: Wi-Fi down for 10 min", out);

  info = diag::RestartInfo{};
  info.cause = ResetCause::kPanic;
  info.crash = sampleCrash();
  strcpy(info.crash.reason, "LoadProhibited");
  TEST_ASSERT_TRUE(info.crashThisBoot());
  diag::describe(info, out, sizeof(out));
  TEST_ASSERT_EQUAL_STRING("crash in task dns_up: LoadProhibited", out);

  // Watchdog: the task in the record is only whoever ran when it fired (IDLE1 on the
  // board, 2026-10-23); the culprits are in the reason.
  info.cause = ResetCause::kTaskWatchdog;
  strcpy(info.crash.task, "IDLE1");
  strcpy(info.crash.reason, "Task watchdog got triggered: dns_up (CPU 1)");
  diag::describe(info, out, sizeof(out));
  TEST_ASSERT_EQUAL_STRING("crash (task watchdog): dns_up (CPU 1)", out);
  strcpy(info.crash.reason, "Task watchdog got triggered");
  diag::describe(info, out, sizeof(out));
  TEST_ASSERT_EQUAL_STRING("crash (task watchdog): Task watchdog got triggered", out);

  // A record left from an earlier crash doesn't explain a later firmware update.
  info.cause = ResetCause::kSoftware;
  strcpy(info.note, "firmware update");
  TEST_ASSERT_FALSE(info.crashThisBoot());
  diag::describe(info, out, sizeof(out));
  TEST_ASSERT_EQUAL_STRING("restarted by the firmware: firmware update", out);

  info = diag::RestartInfo{};
  info.cause = ResetCause::kPanic;  // crash, but the core dump couldn't be read
  diag::describe(info, out, sizeof(out));
  TEST_ASSERT_EQUAL_STRING("crash", out);

  char tiny[6];
  info.cause = ResetCause::kPowerOn;
  diag::describe(info, tiny, sizeof(tiny));
  TEST_ASSERT_EQUAL_STRING("power", tiny);  // truncated, still terminated
}

static void test_liveness_flags_only_silent_armed_activities() {
  FakeClock clock;
  diag::LivenessMonitor m(clock);
  const int web = m.add("web task", 180000, true);
  const int dl = m.add("blocklist download", 360000, false);
  TEST_ASSERT_EQUAL(0, web);
  TEST_ASSERT_EQUAL(1, dl);
  TEST_ASSERT_NULL(m.check());

  for (int i = 0; i < 100; i++) {  // a busy web task: beats keep it alive for hours
    clock.advanceMs(170000);
    m.beat(web);
    TEST_ASSERT_NULL(m.check());
  }
  clock.advanceMs(180001);  // silent just past its limit
  TEST_ASSERT_EQUAL_STRING("web task", m.check());
  m.beat(web);
  TEST_ASSERT_NULL(m.check());

  // The download is only watched while armed; arming counts as a beat.
  clock.advanceMs(10 * 60000);
  m.beat(web);
  TEST_ASSERT_NULL(m.check());  // disarmed: an old beat doesn't matter
  m.arm(dl);
  clock.advanceMs(359000);
  m.beat(web);
  TEST_ASSERT_NULL(m.check());
  clock.advanceMs(2000);  // 6 min after arming, no beat: stuck however busy it looks
  m.beat(web);
  TEST_ASSERT_EQUAL_STRING("blocklist download", m.check());
  m.disarm(dl);
  TEST_ASSERT_NULL(m.check());
}

static void test_liveness_survives_the_32_bit_millisecond_wrap() {
  FakeClock clock;
  clock.advanceMs(0xFFFFFFFFull - 30000 - 1000);  // 30 s before the 32-bit wrap
  diag::LivenessMonitor m(clock);
  const int up = m.add("upstream task", 30000, true);
  for (int i = 0; i < 10; i++) {  // beats across the wrap
    clock.advanceMs(20000);
    m.beat(up);
    TEST_ASSERT_NULL(m.check());
  }
  clock.advanceMs(30001);
  TEST_ASSERT_EQUAL_STRING("upstream task", m.check());
}

static void test_liveness_stuck_now_reads_without_checking() {
  // GET /api/health asks from the web task; that must not count as the checker running.
  FakeClock clock;
  diag::LivenessMonitor m(clock);
  const int up = m.add("upstream task", 10000, true);
  m.check();
  const uint32_t checked = m.lastCheckMs();
  TEST_ASSERT_NULL(m.stuckNow());
  clock.advanceMs(10001);
  TEST_ASSERT_EQUAL_STRING("upstream task", m.stuckNow());
  TEST_ASSERT_EQUAL_UINT32(checked, m.lastCheckMs());  // unchanged
  TEST_ASSERT_TRUE(m.checkerStalled(10000));           // still visible as stalled
  m.beat(up);
  TEST_ASSERT_NULL(m.stuckNow());
}

static void test_liveness_checker_is_watched_too() {
  FakeClock clock;
  diag::LivenessMonitor m(clock);
  TEST_ASSERT_FALSE(m.checkerStalled(30000));  // never ran yet: not judged
  TEST_ASSERT_EQUAL_UINT32(0, m.lastCheckMs());
  m.check();
  TEST_ASSERT_TRUE(m.lastCheckMs() != 0);
  clock.advanceMs(29000);
  TEST_ASSERT_FALSE(m.checkerStalled(30000));
  clock.advanceMs(2000);
  TEST_ASSERT_TRUE(m.checkerStalled(30000));  // the timer that runs check() stopped
  m.check();
  TEST_ASSERT_FALSE(m.checkerStalled(30000));
}

static void test_liveness_web_task_is_excused_while_an_update_is_on_trial() {
  // As in main.cpp: the web task is registered first, and a LAN host can keep it busy.
  FakeClock clock;
  diag::LivenessMonitor m(clock);
  const int web = m.add("web task", 600000, true);
  const int up = m.add("upstream task", 30000, true);
  for (int i = 0; i < 400; i++) {  // over 30 min, a check every 5 s
    clock.advanceMs(5000);
    m.beat(up);
    TEST_ASSERT_NULL(m.check(web));
  }
  // The trial ends: a full limit from here on, then as without a trial.
  clock.advanceMs(599000);
  m.beat(up);
  TEST_ASSERT_NULL(m.check());
  clock.advanceMs(1001);
  TEST_ASSERT_EQUAL_STRING("web task", m.check());
  m.beat(web);
  TEST_ASSERT_NULL(m.check());

  // Everybody else still counts during a trial, also behind a stuck web task.
  clock.advanceMs(600001);
  TEST_ASSERT_EQUAL_STRING("upstream task", m.check(web));

  // An excuse arms nothing: the task may not run yet.
  m.disarm(web);
  m.beat(up);
  TEST_ASSERT_NULL(m.check(web));
  clock.advanceMs(600001);
  m.beat(up);
  TEST_ASSERT_NULL(m.check());
}

static void test_liveness_table_limits_and_bad_ids() {
  FakeClock clock;
  diag::LivenessMonitor m(clock);
  for (int i = 0; i < diag::LivenessMonitor::kMaxActivities; i++)
    TEST_ASSERT_EQUAL(i, m.add("x", 1000, true));
  TEST_ASSERT_EQUAL(-1, m.add("one too many", 1000, true));
  m.beat(-1);  // ignored, never out of bounds
  m.arm(99);
  m.disarm(diag::LivenessMonitor::kMaxActivities);
  TEST_ASSERT_NULL(m.check());
}

static void test_liveness_concurrent_beats_never_false_alarm() {
  // Beats, arm/disarm and checks from different threads, as on the board (web task,
  // maintenance task, esp_timer task). With every activity beating well inside its
  // limit, check() must never report one.
  FakeClock clock;  // time stands still: only the races are exercised
  diag::LivenessMonitor m(clock);
  const int a = m.add("a", 1000, true);
  const int b = m.add("b", 1000, false);
  std::atomic<bool> stop{false};
  std::atomic<int> alarms{0};
  std::thread beater([&] {
    while (!stop.load()) {
      m.beat(a);
      m.arm(b);
      m.beat(b);
      m.disarm(b);
    }
  });
  for (int i = 0; i < 200000; i++)
    if (m.check()) alarms++;
  stop.store(true);
  beater.join();
  TEST_ASSERT_EQUAL(0, alarms.load());
}

static void test_condense_task_watchdog_panic_text() {
  char out[96];
  // Exactly what the board reported (it was cut off at 96 chars before culprits).
  diag::condensePanicReason(
      "Task watchdog got triggered. The following tasks/users did not reset the "
      "watchdog in time:\n - dns_up (CPU 1)\n",
      out, sizeof(out));
  TEST_ASSERT_EQUAL_STRING("Task watchdog got triggered: dns_up (CPU 1)", out);
  diag::condensePanicReason(
      "Task watchdog got triggered. The following tasks/users did not reset the "
      "watchdog in time:\n - IDLE0 (CPU 0)\n - web (CPU 0)\n",
      out, sizeof(out));
  TEST_ASSERT_EQUAL_STRING("Task watchdog got triggered: IDLE0 (CPU 0), web (CPU 0)", out);
  diag::condensePanicReason("abort() was called at PC 0x42001234\non core 1", out, sizeof(out));
  TEST_ASSERT_EQUAL_STRING("abort() was called at PC 0x42001234 on core 1", out);
  char tiny[12];
  diag::condensePanicReason(
      "Task watchdog got triggered. The following tasks/users did not reset the "
      "watchdog in time:\n - dns_up (CPU 1)\n",
      tiny, sizeof(tiny));
  TEST_ASSERT_EQUAL_STRING("Task watchd", tiny);  // truncated, still terminated
  diag::condensePanicReason(nullptr, out, sizeof(out));
  TEST_ASSERT_EQUAL_STRING("", out);
}

static void test_ota_verdict_keeps_a_healthy_image_after_a_minute() {
  diag::OtaHealthInput in;
  in.wifi = in.dnsRunning = in.webAnswers = true;
  in.uptimeMs = 59000;
  TEST_ASSERT_EQUAL(static_cast<int>(diag::OtaVerdict::kWait), static_cast<int>(diag::otaVerdict(in)));
  in.uptimeMs = 61000;
  TEST_ASSERT_EQUAL(static_cast<int>(diag::OtaVerdict::kMarkValid), static_cast<int>(diag::otaVerdict(in)));
}

static void test_ota_verdict_needs_the_dashboard_too() {
  // Audit 2026-11: an image whose dashboard (and so its update path) was broken was
  // still marked valid; then only a USB flash could fix it.
  diag::OtaHealthInput in;
  in.wifi = in.dnsRunning = true;
  in.webAnswers = false;
  in.uptimeMs = 120000;
  TEST_ASSERT_EQUAL(static_cast<int>(diag::OtaVerdict::kWait), static_cast<int>(diag::otaVerdict(in)));
  // ...but a busy dashboard never forces a rollback: a LAN host holding the web task
  // with a slow request must not be able to downgrade the firmware. It stays pending
  // (rolled back by the bootloader at the next restart if it never answers).
  in.uptimeMs = diag::kOtaGiveUpMs * 10;
  TEST_ASSERT_EQUAL(static_cast<int>(diag::OtaVerdict::kWait), static_cast<int>(diag::otaVerdict(in)));
  in.webAnswers = true;  // the slow client went away
  TEST_ASSERT_EQUAL(static_cast<int>(diag::OtaVerdict::kMarkValid), static_cast<int>(diag::otaVerdict(in)));
}

static void test_an_answered_owner_counts_only_after_the_request_and_the_minute() {
  const uint32_t kAfter = diag::kOtaHealthyAfterMs;
  diag::OwnerAnswered o;
  o.requestEnded(kAfter + 1);  // nobody logged in: strangers don't count
  TEST_ASSERT_FALSE(o.seen());
  o.loggedIn();
  TEST_ASSERT_FALSE(o.seen());  // a handler that hangs or crashes never gets further
  o.requestEnded(kAfter);       // too early, and not kept for later
  o.requestEnded(kAfter + 1);
  TEST_ASSERT_FALSE(o.seen());
  o.loggedIn();
  o.dropped();  // the connection broke off: no answer
  o.requestEnded(kAfter + 2);
  TEST_ASSERT_FALSE(o.seen());
  o.loggedIn();
  o.requestEnded(kAfter + 3);
  TEST_ASSERT_TRUE(o.seen());
  o.requestEnded(kAfter + 4);  // stays
  TEST_ASSERT_TRUE(o.seen());
}

static void test_a_reset_that_was_asked_for_waits_ten_minutes_at_most() {
  using Due = diag::WaitingReset::Due;
  const auto is = [](Due want, Due got) { TEST_ASSERT_EQUAL(static_cast<int>(want), static_cast<int>(got)); };
  const uint32_t kTen = 10 * 60000;
  for (const uint32_t t0 : {0u, 5000u, 0xFFFFFFFFu - 1000u}) {  // millis() starts again after 49.7 days
    diag::WaitingReset r;
    is(Due::kNo, r.tick(true, t0));
    r.ask(t0);
    is(Due::kNow, r.tick(true, t0));  // no trial: at once, and once
    is(Due::kNo, r.tick(true, t0));
    r.ask(t0);
    is(Due::kNo, r.tick(false, t0 + kTen));
    is(Due::kNow, r.tick(true, t0 + kTen));
    r.ask(t0);
    is(Due::kForgotten, r.tick(true, t0 + kTen + 1));  // even if it could run now
    is(Due::kNo, r.tick(true, t0 + kTen + 2));
    r.ask(t0);
    r.ask(t0 + kTen);  // held again: counts from then
    is(Due::kNow, r.tick(true, t0 + kTen + 5));
  }
}

static void test_ota_verdict_rolls_back_without_wifi_or_dns() {
  diag::OtaHealthInput in;
  in.webAnswers = true;
  in.uptimeMs = in.outageMs = diag::kOtaGiveUpMs + 1;
  TEST_ASSERT_EQUAL(static_cast<int>(diag::OtaVerdict::kRollback), static_cast<int>(diag::otaVerdict(in)));
  // The boot guard (setup() never finishing) fires later than the in-loop check.
  TEST_ASSERT_TRUE(diag::kOtaBootGuardMs > diag::kOtaGiveUpMs);
}

// A trial that doesn't end because a LAN host holds the web task. maintainOtaHealth() asks every 2 s.
struct Trial {
  explicit Trial(uint32_t startMs = 0) : now(startMs) {}
  // Runs on for `ms`. The time of the rollback, 0 if there was none.
  uint32_t run(bool wifi, bool dns, uint32_t ms) {
    for (const uint32_t end = now + ms; now != end;) {
      now += 2000;
      diag::OtaHealthInput in;
      in.uptimeMs = now;
      in.wifi = wifi;
      in.dnsRunning = dns;
      in.outageMs = outage.tick(wifi && dns, now);
      if (diag::otaVerdict(in) == diag::OtaVerdict::kRollback) return now;
    }
    return 0;
  }
  uint32_t now;
  diag::OtaOutage outage;
};
constexpr uint32_t kMinute = 60000;

static void test_a_short_outage_never_rolls_back() {
  Trial t;
  TEST_ASSERT_EQUAL_UINT32(0, t.run(true, true, 6 * kMinute));
  TEST_ASSERT_EQUAL_UINT32(0, t.run(false, true, 2000));
  for (int i = 0; i < 100; i++) {  // again and again, Wi-Fi or DNS
    TEST_ASSERT_EQUAL_UINT32(0, t.run(true, true, 2000));
    TEST_ASSERT_EQUAL_UINT32(0, t.run(i % 2, !(i % 2), 4 * kMinute));
  }
}

static void test_five_minutes_without_a_break_roll_back() {
  // Never there: counted from the start, also if setup() took a while.
  for (const uint32_t firstTick : {0u, 100000u}) {
    Trial never(firstTick);
    TEST_ASSERT_EQUAL_UINT32(diag::kOtaGiveUpMs + 2000, never.run(false, true, 10 * kMinute));
  }
  Trial noDns;
  TEST_ASSERT_EQUAL_UINT32(diag::kOtaGiveUpMs + 2000, noDns.run(true, false, 10 * kMinute));
  // There, then gone. Counted from when it was first seen missing; Wi-Fi and DNS count as one.
  Trial t;
  t.run(true, true, 6 * kMinute);
  TEST_ASSERT_EQUAL_UINT32(0, t.run(false, true, 3 * kMinute));
  TEST_ASSERT_EQUAL_UINT32(11 * kMinute + 4000, t.run(true, false, 3 * kMinute));
}

static void test_outages_survive_the_millisecond_wrap() {
  Trial t(0u - 6 * kMinute);
  TEST_ASSERT_EQUAL_UINT32(0, t.run(true, true, 6 * kMinute + 2000));  // up to just after the wrap
  TEST_ASSERT_EQUAL_UINT32(0, t.run(false, true, 4 * kMinute));
  TEST_ASSERT_EQUAL_UINT32(0, t.run(true, true, 2000));
  Trial across(0u - 6 * kMinute);
  across.run(true, true, 4 * kMinute);  // gone 2 min before the wrap
  TEST_ASSERT_EQUAL_UINT32(3 * kMinute + 4000, across.run(false, true, 10 * kMinute));
}

static void test_an_outage_is_not_assumed_while_nobody_looked() {
  // The maintenance task was in a download for longer than kOtaGiveUpMs.
  diag::OtaOutage o;
  TEST_ASSERT_EQUAL_UINT32(0, o.tick(true, 60000));
  TEST_ASSERT_EQUAL_UINT32(0, o.tick(false, 460000));
  TEST_ASSERT_EQUAL_UINT32(2000, o.tick(false, 462000));
  TEST_ASSERT_EQUAL_UINT32(0, o.tick(false, 862000));  // it may have been back meanwhile
  TEST_ASSERT_EQUAL_UINT32(30000, o.tick(false, 892000));
}

// ---- a start that hangs before Wi-Fi is up ----

static void test_lean_start_only_after_a_start_that_ended_before_wifi() {
  using diag::ResetCause;
  // The mark is still set: the last start never got as far as Wi-Fi.
  for (const ResetCause c : {ResetCause::kSoftware, ResetCause::kPanic, ResetCause::kTaskWatchdog,
                             ResetCause::kInterruptWatchdog, ResetCause::kOtherWatchdog})
    TEST_ASSERT_TRUE(diag::leanStart(c, true));
  // Power or the reset button: a new try with everything. RTC memory holds garbage then.
  for (const ResetCause c : {ResetCause::kPowerOn, ResetCause::kExternal, ResetCause::kBrownout,
                             ResetCause::kUnknown, ResetCause::kUsb})
    TEST_ASSERT_FALSE(diag::leanStart(c, true));
  TEST_ASSERT_FALSE(diag::leanStart(ResetCause::kSoftware, false));
  TEST_ASSERT_FALSE(diag::leanStart(ResetCause::kPanic, false));
}

static void test_a_hung_start_restarts_once_at_most() {
  int restarts = 0;
  bool mark = false;
  diag::ResetCause cause = diag::ResetCause::kPowerOn;
  for (int boot = 0; boot < 10; boot++) {  // every start hangs, whatever is left out
    const bool lean = diag::leanStart(cause, mark);
    mark = true;
    if (!diag::restartHungStart(lean, false)) break;
    restarts++;
    cause = diag::ResetCause::kSoftware;
  }
  TEST_ASSERT_EQUAL(1, restarts);
  // An unconfirmed update: a restart would be the rollback, which has its own guard.
  TEST_ASSERT_FALSE(diag::restartHungStart(false, true));
}

int main(int, char**) {
  UNITY_BEGIN();
  RUN_TEST(test_lean_start_only_after_a_start_that_ended_before_wifi);
  RUN_TEST(test_a_hung_start_restarts_once_at_most);
  RUN_TEST(test_ota_verdict_keeps_a_healthy_image_after_a_minute);
  RUN_TEST(test_ota_verdict_needs_the_dashboard_too);
  RUN_TEST(test_an_answered_owner_counts_only_after_the_request_and_the_minute);
  RUN_TEST(test_a_reset_that_was_asked_for_waits_ten_minutes_at_most);
  RUN_TEST(test_ota_verdict_rolls_back_without_wifi_or_dns);
  RUN_TEST(test_a_short_outage_never_rolls_back);
  RUN_TEST(test_five_minutes_without_a_break_roll_back);
  RUN_TEST(test_outages_survive_the_millisecond_wrap);
  RUN_TEST(test_an_outage_is_not_assumed_while_nobody_looked);
  RUN_TEST(test_reset_cause_follows_idf_order);
  RUN_TEST(test_only_panics_and_watchdogs_count_as_crashes);
  RUN_TEST(test_backtrace_is_ready_for_addr2line);
  RUN_TEST(test_describe_restart);
  RUN_TEST(test_condense_task_watchdog_panic_text);
  RUN_TEST(test_liveness_flags_only_silent_armed_activities);
  RUN_TEST(test_liveness_survives_the_32_bit_millisecond_wrap);
  RUN_TEST(test_liveness_checker_is_watched_too);
  RUN_TEST(test_liveness_stuck_now_reads_without_checking);
  RUN_TEST(test_liveness_web_task_is_excused_while_an_update_is_on_trial);
  RUN_TEST(test_liveness_table_limits_and_bad_ids);
  RUN_TEST(test_liveness_concurrent_beats_never_false_alarm);
  return UNITY_END();
}
