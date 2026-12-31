// The board itself: a short press of BOOT (util::PauseButton), the status light
// (diag::StatusLight) and the strength of the Wi-Fi signal (diag::WifiSignal).
#include <unity.h>

#include <cstring>
#include <initializer_list>
#include <string>
#include <vector>

#include "diag/light_driver.h"
#include "diag/status_light.h"
#include "diag/wifi_signal.h"
#include "util/button_hold.h"
#include "util/pause_button.h"

void setUp() {}
void tearDown() {}

using util::PauseButton;

// Drives the line the way the maintenance task does, every 10 ms, next to the 10 s hold.
struct Button {
  PauseButton pause;
  util::ButtonHold hold;
  uint32_t t;
  int presses = 0, resets = 0;

  explicit Button(uint32_t start = 1000, bool ready = true) : t(start) {
    if (ready) up(PauseButton::kStartMs + PauseButton::kQuietMs);
  }
  void line(bool low, uint32_t ms, uint32_t step = 10) {
    for (uint32_t k = 0; k < ms; k += step, t += step) {
      if (pause.tick(low, t)) presses++;
      if (hold.tick(low, t)) resets++;
    }
  }
  void down(uint32_t ms) { line(true, ms); }
  void up(uint32_t ms) { line(false, ms); }
};

static void test_a_short_press_counts_once() {
  for (uint32_t ms : {70u, 200u, 800u, 1500u}) {
    Button b;
    b.down(ms);
    TEST_ASSERT_EQUAL(0, b.presses);  // nothing while it is held
    b.up(PauseButton::kSettleMs - 100);
    TEST_ASSERT_EQUAL(0, b.presses);
    b.up(200);
    TEST_ASSERT_EQUAL_MESSAGE(1, b.presses, "press");
    b.up(60000);
    TEST_ASSERT_EQUAL(1, b.presses);
    b.down(ms);
    b.up(3000);
    TEST_ASSERT_EQUAL(2, b.presses);
    TEST_ASSERT_EQUAL(0, b.resets);
  }
}

static void test_too_short_and_too_long_do_nothing() {
  for (uint32_t ms : {10u, 30u, 50u, 1520u, 3000u, 9000u}) {
    Button b;
    b.down(ms);
    b.up(5000);
    TEST_ASSERT_EQUAL(0, b.presses);
    TEST_ASSERT_EQUAL(0, b.resets);
  }
}

static void test_the_ten_second_hold_only_resets() {
  Button b;
  b.down(10500);
  b.up(20);
  b.down(20);  // a bounce when the finger leaves
  b.up(5000);
  TEST_ASSERT_EQUAL(1, b.resets);
  TEST_ASSERT_EQUAL(0, b.presses);
}

static void test_a_held_line_does_nothing() {
  Button b;  // a serial tool that keeps DTR on, then closes
  b.down(120000);
  b.up(5000);
  TEST_ASSERT_EQUAL(0, b.presses);
  TEST_ASSERT_EQUAL(0, b.resets);
  Button low(1000, false);  // low since before the first look
  low.down(800);
  low.up(5000);
  TEST_ASSERT_EQUAL(0, low.presses);
}

static void test_presses_around_a_restart_do_nothing() {
  Button b(1000, false);
  for (uint32_t at = 0; at + 3000 < PauseButton::kStartMs; at += 3000) {
    b.up(2800);
    b.down(200);
  }
  b.up(1000);
  TEST_ASSERT_EQUAL(0, b.presses);
  // Began too early, released later.
  Button late(1000, false);
  late.up(PauseButton::kStartMs - 100);
  late.down(300);
  late.up(3000);
  TEST_ASSERT_EQUAL(0, late.presses);
  late.down(300);
  late.up(3000);
  TEST_ASSERT_EQUAL(1, late.presses);
}

static void test_fast_pulses_do_nothing() {
  // From the first pulse to the last one, whatever their rhythm up to two a second.
  for (uint32_t low : {20u, 60u, 100u, 250u})
    for (uint32_t high : {20u, 60u, 100u, 250u, 450u}) {
      Button b;
      for (int i = 0; i < 40; i++) {
        b.down(low);
        b.up(high);
      }
      b.up(5000);
      TEST_ASSERT_EQUAL(0, b.presses);
    }
}

static void test_a_busy_task_does_not_guess() {
  Button b;
  b.down(100);
  b.t += PauseButton::kMaxGapMs + 100;  // nobody looked: how long it was held is unknown
  b.up(5000);
  TEST_ASSERT_EQUAL(0, b.presses);
  b.down(100);
  b.up(100);
  b.t += PauseButton::kMaxGapMs + 100;  // the same right after it
  b.up(5000);
  TEST_ASSERT_EQUAL(0, b.presses);
  b.t += 200000;  // a download; then a press right away: what came before it is unknown
  b.down(200);
  b.up(3000);
  TEST_ASSERT_EQUAL(0, b.presses);
  b.down(200);
  b.up(3000);
  TEST_ASSERT_EQUAL(1, b.presses);
}

static void test_switching_it_off_forgets_a_press() {
  Button b;
  b.down(200);
  b.pause.reset();
  b.up(5000);
  TEST_ASSERT_EQUAL(0, b.presses);
}

static void test_press_works_across_the_millis_wrap() {
  Button b(0xFFFFFFFFu - PauseButton::kStartMs - PauseButton::kQuietMs - 100);
  b.down(300);
  b.up(3000);
  TEST_ASSERT_EQUAL(1, b.presses);
}

static void test_starts_of_a_pause_are_bounded() {
  PauseButton b;
  uint32_t t = 0xFFFFF000;
  for (int i = 0; i < PauseButton::kMaxPauses; i++, t += 5000) TEST_ASSERT_TRUE(b.mayPause(t));
  TEST_ASSERT_FALSE(b.mayPause(t));
  b.reset();  // switching the setting off and on is no way round it
  TEST_ASSERT_FALSE(b.mayPause(t));
  TEST_ASSERT_TRUE(b.mayPause(0xFFFFF000 + PauseButton::kPausesWindowMs));
}

// ---- status light

using diag::LightColor;
using diag::LightMode;
using diag::StatusLight;

struct Light {
  StatusLight light;
  uint32_t t = 0xFFFFF000;
  LightMode mode = LightMode::kAlways;
  // One letter for each step: - dark, W working, P paused, X problem.
  std::string run(bool problem, bool paused, int steps, uint32_t step = 500) {
    std::string s;
    for (int i = 0; i < steps; i++, t += step) {
      const LightColor c = light.tick(mode, problem, paused, t);
      s += c == LightColor{} ? '-' : c == diag::kLightWorking ? 'W' : c == diag::kLightPaused ? 'P' : 'X';
    }
    return s;
  }
};

static void test_light_states_differ_without_colour() {
  Light l;
  TEST_ASSERT_EQUAL_STRING("WWWWWWWWWW", l.run(false, false, 10).c_str());       // steady
  TEST_ASSERT_EQUAL_STRING("PPPP----PPPP----", l.run(false, true, 16).c_str());  // slow
  TEST_ASSERT_EQUAL_STRING("WW", l.run(false, false, 2).c_str());
  l.run(true, false, 20);
  TEST_ASSERT_EQUAL_STRING("X-X-X-X-", l.run(true, true, 8).c_str());  // quick, and before "paused"
  TEST_ASSERT_EQUAL_STRING("PPPP----", l.run(false, true, 8).c_str());
}

static void test_light_rhythm_survives_uneven_steps() {
  Light l;
  l.run(true, false, 41, 250);
  int changes = 0;
  char last = 0;
  for (const char c : l.run(true, false, 400, 53)) {  // while the board looks for its Wi-Fi
    if (last && c != last) changes++;
    last = c;
  }
  TEST_ASSERT_INT_WITHIN(8, 48, changes);  // 21.2 s, about twice a second
}

static void test_light_waits_before_it_calls_something_a_problem() {
  Light l;
  TEST_ASSERT_EQUAL_STRING("--------------------", l.run(true, false, 20).c_str());  // starting
  TEST_ASSERT_EQUAL_STRING("X-X-", l.run(true, false, 4).c_str());
  TEST_ASSERT_EQUAL_STRING("WW", l.run(false, false, 2).c_str());
  // The Wi-Fi is away for a few seconds.
  TEST_ASSERT_EQUAL_STRING("WWWWWWWWWW", l.run(true, false, 10).c_str());
  TEST_ASSERT_EQUAL_STRING("W", l.run(false, false, 1).c_str());
  TEST_ASSERT_EQUAL_STRING("WWWWWWWWWWWWWWWWWWWW", l.run(true, false, 20).c_str());  // counts anew
}

static void test_light_modes() {
  Light l;
  l.mode = LightMode::kProblems;
  TEST_ASSERT_EQUAL_STRING("----", l.run(false, false, 4).c_str());
  TEST_ASSERT_EQUAL_STRING("----", l.run(false, true, 4).c_str());
  l.run(true, false, 20);
  TEST_ASSERT_EQUAL_STRING("X-X-", l.run(true, false, 4).c_str());
  l.mode = LightMode::kOff;
  TEST_ASSERT_EQUAL_STRING("----", l.run(true, false, 4).c_str());

  LightMode m = LightMode::kAlways;
  for (LightMode x : {LightMode::kOff, LightMode::kProblems, LightMode::kAlways}) {
    TEST_ASSERT_TRUE(diag::parseLightMode(diag::lightModeName(x), m));
    TEST_ASSERT_TRUE(m == x);
  }
  for (const char* bad : {"", "on", "Off", "1", "problem"}) TEST_ASSERT_FALSE(diag::parseLightMode(bad, m));
}

static void test_light_is_dim_and_its_pins_are_safe() {
  for (const LightColor c : {diag::kLightWorking, diag::kLightPaused, diag::kLightProblem})
    for (const uint8_t v : {c.r, c.g, c.b}) TEST_ASSERT_LESS_OR_EQUAL(255 * 5 / 100, v);
  for (uint32_t pin = 0; pin < 300; pin++)
    TEST_ASSERT_EQUAL(pin == 38 || pin == 48, diag::validLightPin(pin));
}

static void test_what_counts_as_a_problem() {
  const diag::LightFacts good{true, true, true, true, true};
  TEST_ASSERT_FALSE(good.problem());
  for (bool diag::LightFacts::* f :
       {&diag::LightFacts::wifi, &diag::LightFacts::dns, &diag::LightFacts::upstream, &diag::LightFacts::list,
        &diag::LightFacts::storage}) {
    diag::LightFacts x = good;
    x.*f = false;
    TEST_ASSERT_TRUE(x.problem());
  }
  using upstream::HealthState;
  upstream::UpstreamStatus s[2];
  TEST_ASSERT_TRUE(diag::anyUpstreamUsable(s, 2));  // nothing tried yet
  s[0].state = HealthState::kDown;
  TEST_ASSERT_TRUE(diag::anyUpstreamUsable(s, 2));
  s[1].state = HealthState::kProbing;
  TEST_ASSERT_FALSE(diag::anyUpstreamUsable(s, 2));
  s[1].state = HealthState::kDegraded;
  TEST_ASSERT_TRUE(diag::anyUpstreamUsable(s, 2));
  TEST_ASSERT_FALSE(diag::anyUpstreamUsable(s, 0));
}

// ---- the LED behind it

struct FakeLed final : hal::ILightOutput {
  std::string log;     // "48:0,6,2" per write, "!" after a failed one, "release 48"
  int fail = 0;        // so many writes fail
  bool lit = true;     // left on by the last run
  bool stuck = false;  // refuses everything until release()
  std::vector<uint32_t> times;
  const uint32_t* now = nullptr;
  bool write(uint8_t pin, uint8_t r, uint8_t g, uint8_t b) override {
    times.push_back(*now);
    log += std::to_string(pin) + (r || g || b ? "+" : "-");
    const bool ok = fail <= 0 && !stuck;
    if (fail > 0) fail--;
    log += ok ? " " : "! ";
    if (ok) lit = r || g || b;
    return ok;
  }
  void release(uint8_t pin) override {
    stuck = false;
    log += "release" + std::to_string(pin) + " ";
  }
};

struct Driven {
  FakeLed led;
  diag::LightDriver driver{led};
  uint32_t t = 0xFFFFFC00;
  LightMode mode = LightMode::kAlways;
  uint8_t pin = 48;
  bool paused = false;
  int reports = 0;
  Driven() { led.now = &t; }
  std::string run(int steps, uint32_t step = 500) {
    led.log.clear();
    for (int i = 0; i < steps; i++, t += step) {
      driver.tick(mode, pin, false, paused, t);
      if (driver.takeFailed()) reports++;
    }
    return led.log;
  }
};

static void test_led_off_never_touches_the_pin() {
  Driven d;
  d.mode = LightMode::kOff;
  TEST_ASSERT_EQUAL_STRING("", d.run(100).c_str());
  d.pin = 38;
  TEST_ASSERT_EQUAL_STRING("", d.run(100).c_str());
}

static void test_led_is_written_on_change_and_left_dark() {
  Driven d;
  TEST_ASSERT_EQUAL_STRING("48+ ", d.run(100).c_str());
  d.pin = 38;
  TEST_ASSERT_EQUAL_STRING("48- release48 38+ ", d.run(100).c_str());
  d.mode = LightMode::kOff;
  TEST_ASSERT_EQUAL_STRING("38- release38 ", d.run(100).c_str());
  d.mode = LightMode::kProblems;  // lit since before the restart, perhaps
  TEST_ASSERT_EQUAL_STRING("38- ", d.run(100).c_str());
  d.mode = LightMode::kOff;
  TEST_ASSERT_EQUAL_STRING("release38 ", d.run(100).c_str());  // is dark already
}

static void test_late_writes_over_weeks_do_not_freeze_it() {
  Driven d;
  d.run(2);
  for (int i = 0; i < 20; i++) {
    d.paused = !d.paused;
    d.led.fail = 1;
    TEST_ASSERT_EQUAL_STRING("48+! 48+ ", d.run(3).c_str());
    d.run(200);
  }
  TEST_ASSERT_EQUAL(0, d.reports);
}

static void test_off_after_a_late_write_is_dark() {
  for (int fail = 1; fail <= 7; fail++) {
    Driven d;
    d.run(2);
    d.paused = true;
    d.led.fail = fail;  // while the colour changes, and while it is switched off
    d.run(1);
    d.mode = LightMode::kOff;
    d.run(400);
    TEST_ASSERT_FALSE(d.led.lit);
    TEST_ASSERT_EQUAL_STRING("", d.run(10).c_str());  // and released
  }
}

static void test_led_failures_in_a_row_wait_a_minute() {
  Driven d;
  d.led.fail = 1000;
  d.run(1200);  // 10 minutes
  TEST_ASSERT_EQUAL(1, d.reports);
  TEST_ASSERT_INT_WITHIN(3, 30, d.led.times.size());  // three a minute
  d.led.fail = 0;
  d.run(130);
  TEST_ASSERT_TRUE(d.led.lit);
  d.paused = true;
  d.led.fail = 1000;
  d.run(20);
  TEST_ASSERT_EQUAL(2, d.reports);  // a new series
  d.mode = LightMode::kOff;         // doesn't wait for the minute
  d.led.fail = 0;
  TEST_ASSERT_EQUAL_STRING("48- release48 ", d.run(1).c_str());
}

static void test_a_channel_that_lost_its_done_recovers() {
  for (int what = 0; what < 3; what++) {
    Driven d;
    d.run(2);
    d.led.stuck = true;
    if (what == 0) d.paused = true;  // stays on this pin
    if (what == 1) d.pin = 38;
    if (what == 2) d.mode = LightMode::kOff;
    TEST_ASSERT_NULL(strstr(d.run(100).c_str(), "release"));  // not while a message may be under way
    d.run(30);                                                // 65 s in all
    TEST_ASSERT_FALSE(d.led.stuck);
    d.paused = false;
    d.run(20);
    TEST_ASSERT_EQUAL(what != 2, d.led.lit);
    if (what == 2) TEST_ASSERT_EQUAL_STRING("", d.run(200).c_str());
  }
}

static void test_one_late_write_counts_once_in_a_fast_loop() {
  Driven d;  // the setup pages come by every 2 ms
  d.led.fail = 1000;
  d.run(150, 2);  // the peripheral is held up for 300 ms
  d.led.fail = 0;
  d.run(1000, 2);
  TEST_ASSERT_EQUAL(2, d.led.times.size());
  TEST_ASSERT_EQUAL(0, d.reports);
}

// ---- Wi-Fi signal

struct Signal {
  diag::WifiSignal signal;
  uint32_t t = 0xFFFF0000;
  int changes = 0;
  void at(int rssi, int minutes, int swing = 0) {
    for (int i = 0; i < minutes * 6; i++, t += 10000) {
      const bool was = signal.weak();
      signal.sample(rssi + (i % 2 ? swing : -swing), t);
      if (signal.weak() != was) changes++;
    }
  }
};

static void test_weak_signal_needs_minutes() {
  Signal s;
  s.at(-60, 10);
  s.at(-85, 4);
  TEST_ASSERT_FALSE(s.signal.weak());
  s.at(-85, 4);
  TEST_ASSERT_TRUE(s.signal.weak());
  s.at(-60, 4);
  TEST_ASSERT_TRUE(s.signal.weak());
  s.at(-60, 4);
  TEST_ASSERT_FALSE(s.signal.weak());
  TEST_ASSERT_EQUAL(2, s.changes);
}

static void test_weak_signal_limits() {
  Signal at80, at81, back75, back74;
  at80.at(-60, 5);
  at80.at(-80, 60);  // many homes work well with this
  TEST_ASSERT_FALSE(at80.signal.weak());
  at81.at(-60, 5);
  at81.at(-81, 60);
  TEST_ASSERT_TRUE(at81.signal.weak());
  back75.at(-85, 10);
  back75.at(-75, 60);
  TEST_ASSERT_TRUE(back75.signal.weak());
  back74.at(-85, 10);
  back74.at(-74, 60);
  TEST_ASSERT_FALSE(back74.signal.weak());
}

static void test_a_signal_that_jumps_gives_one_warning() {
  Signal s;
  s.at(-83, 600, 6);  // -89 and -77 in turn for 10 hours
  TEST_ASSERT_TRUE(s.signal.weak());
  TEST_ASSERT_EQUAL(1, s.changes);
  Signal ok;
  ok.at(-77, 600, 6);
  TEST_ASSERT_EQUAL(0, ok.changes);
}

static void test_a_link_that_drops_again_and_again_still_warns() {
  Signal s;
  for (int i = 0; i < 6; i++) {
    s.at(-86, 2);
    s.t += 60000;  // no connection, no samples
  }
  TEST_ASSERT_TRUE(s.signal.weak());
  // Time without samples doesn't count.
  Signal gap;
  gap.signal.sample(-86, 0);
  gap.signal.sample(-86, 3600000);
  gap.signal.sample(-86, 7200000);
  TEST_ASSERT_FALSE(gap.signal.weak());
  gap.signal.sample(0, 7210000);  // not a reading
  TEST_ASSERT_EQUAL(-86, gap.signal.average());
}

int main() {
  UNITY_BEGIN();
  RUN_TEST(test_a_short_press_counts_once);
  RUN_TEST(test_too_short_and_too_long_do_nothing);
  RUN_TEST(test_the_ten_second_hold_only_resets);
  RUN_TEST(test_a_held_line_does_nothing);
  RUN_TEST(test_presses_around_a_restart_do_nothing);
  RUN_TEST(test_fast_pulses_do_nothing);
  RUN_TEST(test_a_busy_task_does_not_guess);
  RUN_TEST(test_switching_it_off_forgets_a_press);
  RUN_TEST(test_press_works_across_the_millis_wrap);
  RUN_TEST(test_starts_of_a_pause_are_bounded);
  RUN_TEST(test_light_states_differ_without_colour);
  RUN_TEST(test_light_rhythm_survives_uneven_steps);
  RUN_TEST(test_light_waits_before_it_calls_something_a_problem);
  RUN_TEST(test_light_modes);
  RUN_TEST(test_light_is_dim_and_its_pins_are_safe);
  RUN_TEST(test_what_counts_as_a_problem);
  RUN_TEST(test_led_off_never_touches_the_pin);
  RUN_TEST(test_led_is_written_on_change_and_left_dark);
  RUN_TEST(test_late_writes_over_weeks_do_not_freeze_it);
  RUN_TEST(test_off_after_a_late_write_is_dark);
  RUN_TEST(test_led_failures_in_a_row_wait_a_minute);
  RUN_TEST(test_a_channel_that_lost_its_done_recovers);
  RUN_TEST(test_one_late_write_counts_once_in_a_fast_loop);
  RUN_TEST(test_weak_signal_needs_minutes);
  RUN_TEST(test_weak_signal_limits);
  RUN_TEST(test_a_signal_that_jumps_gives_one_warning);
  RUN_TEST(test_a_link_that_drops_again_and_again_still_warns);
  return UNITY_END();
}
