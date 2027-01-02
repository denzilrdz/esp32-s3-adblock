// Tests for lib/core/clients: the blocking pause timer and the per-client share of pending
// queries. Devices, their names and bans: test_devices.

#include <unity.h>

#include <cstring>
#include <string>

#include "clients/inflight_limiter.h"
#include "clients/pause_api.h"
#include "clients/pause_timer.h"

using clients::PauseTimer;

void setUp() {}
void tearDown() {}

// IPv4 in network byte order, as lwIP and Arduino's IPAddress store it.
static uint32_t ip(uint8_t a, uint8_t b, uint8_t c, uint8_t d) {
  const uint8_t bytes[4] = {a, b, c, d};
  uint32_t v;
  memcpy(&v, bytes, 4);
  return v;
}

static void test_pause_for_a_time_then_resume_on_its_own() {
  PauseTimer p;
  const uint64_t t0 = 5000;
  TEST_ASSERT_TRUE(p.blockingOn(t0));
  p.pause(t0, 300);  // "Pause 5 min"
  TEST_ASSERT_FALSE(p.blockingOn(t0));
  TEST_ASSERT_EQUAL_UINT32(300, p.resumeInSeconds(t0));
  TEST_ASSERT_EQUAL_UINT32(120, p.resumeInSeconds(t0 + 180000));
  TEST_ASSERT_FALSE(p.blockingOn(t0 + 299999));
  TEST_ASSERT_TRUE(p.blockingOn(t0 + 300000));  // back on by itself
  TEST_ASSERT_EQUAL_UINT32(0, p.resumeInSeconds(t0 + 300000));
}

static void test_pause_until_resumed() {
  PauseTimer p;
  p.pause(1000, 0);
  TEST_ASSERT_FALSE(p.blockingOn(1000 + 30ULL * 24 * 3600 * 1000));  // a month later: still paused
  TEST_ASSERT_EQUAL_UINT32(0, p.resumeInSeconds(5000));              // no countdown
  p.resume();
  TEST_ASSERT_TRUE(p.blockingOn(5000));
}

static void test_resume_early_and_pause_again() {
  PauseTimer p;
  p.pause(0, 3600);
  p.resume();
  TEST_ASSERT_TRUE(p.blockingOn(1000));
  p.pause(2000, 60);  // a new pause replaces the old one
  TEST_ASSERT_FALSE(p.blockingOn(2000));
  TEST_ASSERT_TRUE(p.blockingOn(62000));
}

static std::string pauseJson(PauseTimer& p, uint64_t nowMs) {
  char out[clients::kPauseJsonCap];
  const size_t n = clients::writePauseJson(p.state(nowMs), out, sizeof(out));
  TEST_ASSERT_EQUAL_size_t(strlen(out), n);
  return out;
}

// The whole answer that the pause key gets: no name, device, address or setting.
static void test_pause_key_sees_only_whether_blocking_is_on() {
  PauseTimer p;
  TEST_ASSERT_EQUAL_STRING("{\"blocking\":true,\"secondsLeft\":0}", pauseJson(p, 0).c_str());
  p.pause(1000, 1800);
  TEST_ASSERT_EQUAL_STRING("{\"blocking\":false,\"secondsLeft\":1800}", pauseJson(p, 1000).c_str());
  TEST_ASSERT_EQUAL_STRING("{\"blocking\":false,\"secondsLeft\":1}", pauseJson(p, 1800999).c_str());
  TEST_ASSERT_EQUAL_STRING("{\"blocking\":true,\"secondsLeft\":0}", pauseJson(p, 1801000).c_str());
  p.pause(1000, 0);  // from the dashboard: until it is ended
  TEST_ASSERT_EQUAL_STRING("{\"blocking\":false,\"secondsLeft\":null}", pauseJson(p, 5000).c_str());
  p.pause(0, UINT32_MAX);  // the longest answer fits
  TEST_ASSERT_EQUAL_STRING("{\"blocking\":false,\"secondsLeft\":4294967295}", pauseJson(p, 0).c_str());
  char tiny[10];
  TEST_ASSERT_EQUAL_size_t(0, clients::writePauseJson(p.state(0), tiny, sizeof(tiny)));
}

static void test_pause_key_can_only_ask_for_a_pause_that_ends() {
  using clients::PauseRequest;
  const struct {
    const char* text;
    uint32_t minutes;
  } good[] = {{"1", 1}, {"30", 30}, {"0030", 30}, {"1440", 1440}};
  for (const auto& ok : good) {
    const PauseRequest r = clients::readPauseRequest("off", ok.text);
    TEST_ASSERT_EQUAL(PauseRequest::kPause, r.what);
    TEST_ASSERT_EQUAL_UINT32(ok.minutes, r.minutes);
  }
  for (const char* bad : {"", "0", "0000", "1441", "9999", "10000", "4294967297", "-5", "+5", " 5", "5 ",
                          "5.5", "5m", "0x5", "forever"})
    TEST_ASSERT_EQUAL(PauseRequest::kBad, clients::readPauseRequest("off", bad).what);
  TEST_ASSERT_EQUAL(PauseRequest::kResume, clients::readPauseRequest("on", "").what);
  TEST_ASSERT_EQUAL(PauseRequest::kBad, clients::readPauseRequest("on", "30").what);
  for (const char* bad : {"", "ON", "OFF", "1", "true", "off ", "offline"}) {
    TEST_ASSERT_EQUAL(PauseRequest::kBad, clients::readPauseRequest(bad, "30").what);
    TEST_ASSERT_EQUAL(PauseRequest::kBad, clients::readPauseRequest(bad, "").what);
  }
  TEST_ASSERT_EQUAL(PauseRequest::kBad, clients::readPauseRequest(nullptr, "5").what);
  TEST_ASSERT_EQUAL(PauseRequest::kBad, clients::readPauseRequest("off", nullptr).what);
}

static void test_long_uptime_has_no_wraparound() {
  // millis() wraps after 49.7 days; the timer works on 64-bit milliseconds.
  PauseTimer p;
  const uint64_t t = 0xFFFFFFF0ULL;  // just before a 32-bit wrap
  p.pause(t, 60);
  TEST_ASSERT_FALSE(p.blockingOn(t + 1000));
  TEST_ASSERT_EQUAL_UINT32(59, p.resumeInSeconds(t + 1000));
  TEST_ASSERT_TRUE(p.blockingOn(t + 60000));
}

static void test_inflight_limiter_caps_each_client_separately() {
  clients::InFlightLimiter lim(3, 8);
  const uint32_t noisy = ip(192, 168, 1, 50), quiet = ip(192, 168, 1, 51);
  for (int i = 0; i < 3; i++) TEST_ASSERT_TRUE(lim.tryAcquire(noisy, 0));
  TEST_ASSERT_FALSE(lim.tryAcquire(noisy, 0));  // at its share
  TEST_ASSERT_TRUE(lim.tryAcquire(quiet, 0));   // others are unaffected
  TEST_ASSERT_EQUAL_UINT16(3, lim.heldBy(noisy));
  lim.release(noisy);
  TEST_ASSERT_TRUE(lim.tryAcquire(noisy, 0));  // a reply frees one
  TEST_ASSERT_FALSE(lim.tryAcquire(noisy, 0));
}

static void test_inflight_limiter_forgets_idle_clients_and_ignores_unknown_releases() {
  clients::InFlightLimiter lim(2, 8);
  lim.release(ip(10, 0, 0, 1));  // never acquired: no effect, no underflow
  TEST_ASSERT_EQUAL_UINT16(0, lim.heldBy(ip(10, 0, 0, 1)));
  // Many clients come and go: entries are reused once a client holds nothing.
  for (int round = 0; round < 10; round++)
    for (uint8_t host = 1; host <= 60; host++) {
      TEST_ASSERT_TRUE(lim.tryAcquire(ip(10, 0, round, host), 0));
      lim.release(ip(10, 0, round, host));
    }
  for (uint8_t host = 1; host <= clients::InFlightLimiter::kMaxTracked; host++)
    TEST_ASSERT_TRUE(lim.tryAcquire(ip(10, 1, 0, host), 0));
  TEST_ASSERT_FALSE(lim.tryAcquire(ip(10, 2, 0, 1), 32));  // table full: refused, not overwritten
  TEST_ASSERT_EQUAL_UINT16(1, clients::InFlightLimiter(0, 0).perClient());  // 0 means at least 1
}

static void test_inflight_limiter_lets_a_lone_busy_client_use_a_free_pool() {
  // Found on the board (2026-11-13): with a hard cap of 16, one browser resolving 40
  // new names at once got SERVFAIL for some of them while nobody else was using DNS.
  // A client may go past its share while plenty of the pool is free; at the share and
  // with the pool nearly used up, it is refused, so others keep the reserve.
  clients::InFlightLimiter lim(16, 8);  // share 16, keep 8 of 32 for everyone else
  const uint32_t browser = ip(192, 168, 68, 100), phone = ip(192, 168, 68, 101);
  int free = 32, got = 0;
  for (int i = 0; i < 40; i++)
    if (free > 0 && lim.tryAcquire(browser, static_cast<size_t>(free))) {
      free--;
      got++;
    }
  TEST_ASSERT_EQUAL(24, got);  // 32 - 8: past its share of 16, but the reserve is kept
  TEST_ASSERT_TRUE(lim.tryAcquire(phone, static_cast<size_t>(free)));  // others still get in
  TEST_ASSERT_FALSE(lim.tryAcquire(browser, static_cast<size_t>(free - 1)));
}

int main(int, char**) {
  UNITY_BEGIN();
  RUN_TEST(test_pause_for_a_time_then_resume_on_its_own);
  RUN_TEST(test_pause_until_resumed);
  RUN_TEST(test_resume_early_and_pause_again);
  RUN_TEST(test_long_uptime_has_no_wraparound);
  RUN_TEST(test_pause_key_sees_only_whether_blocking_is_on);
  RUN_TEST(test_pause_key_can_only_ask_for_a_pause_that_ends);
  RUN_TEST(test_inflight_limiter_caps_each_client_separately);
  RUN_TEST(test_inflight_limiter_lets_a_lone_busy_client_use_a_free_pool);
  RUN_TEST(test_inflight_limiter_forgets_idle_clients_and_ignores_unknown_releases);
  return UNITY_END();
}
