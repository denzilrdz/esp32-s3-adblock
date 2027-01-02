---
name: native-tests
description: Write and run host-side unit tests. Use when adding or fixing any feature or bug (tests are mandatory), creating a fake for a hardware-abstraction interface, running `pio test -e native`, checking coverage, or debugging a failing Unity test.
---

# Native tests (PlatformIO + Unity, runs on macOS)

## Rules

- Every feature and bug fix needs a test. `pio test -e native` must be green before
  committing.
- Only `lib/core/` is testable natively. If logic you need to test lives in `src/`,
  move it into `lib/core/` behind an interface first.
- No real time, randomness, network or filesystem in tests: use the fakes.

## Layout

```
test/
  fakes/                 header-only fakes (FakeClock, FakeRandom, FakeTransport,
                         FakeHttpClient, MemFileSystem, MemKvStore, CapturingLogger,
                         HeapMemory)
                         and builders (dns_builder.h packets, blocklist_builder.h v2 files)
  test_dns/test_main.cpp         parser/builder, EDNS0, malformed, blocked replies,
                                 question case echoed exactly (DNS 0x20)
  test_answer/test_main.cpp      answers that lead to a blocked name or into the home, per device
  test_policy/test_main.cpp      policy order: loopback bypass, ban, rewrite, pause, lists
  test_blocklist/test_main.cpp   hash, index, parent matching, collisions, format
  test_cache/test_main.cpp       TTL decrement/expiry, LRU eviction, negative caching,
                                 CD=1 answers never cached
  test_stale/test_main.cpp       old answers during an outage: forwarder, cache, outage gate and answer
                                 check together, with providers that go away and come back
  test_scheduler/test_main.cpp   02:00 local trigger, dedupe, retry, no-sync gating
  test_upstream/test_main.cpp    fallback chain, health FSM, pipelining, timeouts, blame
                                 windows (stuck bursts), kTooBig, plain-UDP socket rotation
  test_updater/test_main.cpp     ETag, validation, atomic swap, corrupt download, room for
                                 two lists only, a power cut after every file operation
  test_list_source/test_main.cpp uploaded list or URL: order of requests, restarts
                                 between NVS writes
  test_config/test_main.cpp      settings validation, NVS round trip, upstream chain
  test_auth/test_main.cpp        password hashing, setup code, lockout, Host/Origin, sessions,
                                 the read-only key and the pause key
  test_diag/test_main.cpp        restart cause names, crash summary, backtrace text,
                                 software watchdog (LivenessMonitor), OTA rollback verdict,
                                 a start that hangs before Wi-Fi
  test_health/test_main.cpp      GET /api/health: every issue and its boundary, exactly the
                                 allowed JSON fields, boot counters
  test_board/test_main.cpp       a short press of BOOT (pulses, holds, restarts), the status light's
                                 states and rhythm, the weak-signal warning
  test_reset/test_main.cpp       the 10 s BOOT reset: a power cut or failed write at every step
  test_metrics/test_main.cpp     GET /metrics and /api/summary: whole answers (also read by
                                 tools/test_home_assistant.py), nothing private, the longest ones
  test_query_log/test_main.cpp   query log: ring vs a model, wrap, privacy levels, paging,
                                 filters, writers and a reader in threads
  test_history/test_main.cpp     chart counters: hours against unset, stepped and changing
                                 clocks, finished days, today's lists, levels, both files, JSON; TopNames
                                 against exact counts
  test_clients/test_main.cpp     pause timer, per-client in-flight limiter
  test_devices/test_main.cpp     names and bans on a simulated network: new addresses, take-over,
                                 swap, repeater, old and damaged files, random networks vs a model
  test_discovery/test_main.cpp   found names and types: DHCP and mDNS cut at every byte, lies, floods of MACs,
                                 the file, the setting switched off
  test_family/                   profiles: bedtimes over clock changes, services, safe search, the
                                 file, the JSON, devices on a simulated network (a file each)
  test_follow/test_main.cpp      a second blocker: key, sealed messages, copy, restarts, power cuts,
                                 with two boards from tools/sim_board/board.h
  test_help/                     the help page: pauses, requests, floods, refusals, JSON; with real
                                 devices, profiles and rules: what an answer may open, also after a
                                 failed start (service_tests.cpp)
  test_timed_allow/test_main.cpp allow rules with an end: restarts, unsynced clock, clock
                                 steps, last moment, limit, failed saves
  test_why/test_main.cpp         GET /api/why on every layer; report vs real queries over
                                 random rule sets
  test_dns_check/test_main.cpp   "Is it working?": names, addresses, expiry, floods, JSON; whole
                                 devices with two servers, a router, secure DNS, losses
  test_rules/test_main.cpp       DNS rewrites: table, wildcards, loops, expiry, their replies
  test_rewrite_store/test_main.cpp DNS rewrites with their file: no clock, damaged, no memory
  test_safe_file/test_main.cpp   rules/bans/rewrites on flash: failed writes, a power cut at
                                 every step, failed loads never saved over
  test_patterns/test_main.cpp    rules with "*": normal form, matching against the definition; its tables are also
                                 what test_dashboard_logic.py asks the page and the demo
  test_rule_list/test_main.cpp   util::Block and rule lists: edits, full lists of the longest
                                 names, duplicates, no memory at every step (HeapMemory fake)
  test_rule_store/test_main.cpp  both rule lists with their files: saves first, a start without
                                 them, damaged files, no memory; timed allow rules next to
                                 them (one ends during a save); import of both; rules as JSON in pieces
  test_storage/test_main.cpp     mounting without ever formatting unasked, a power cut while formatting
  test_soak/test_main.cpp        DNS pipeline soak under ASan (-DSOAK_SCALE=10 for long)
  test_netsim/test_main.cpp      90 days of bad internet: scheduler + updater + watchdog
  test_local_zones/test_main.cpp localhost, canaries, private zones, resolver.arpa
  test_signature/test_main.cpp   signed updates: trailer in pieces, cut, changed, other keys, target,
                                 version; what each question allows (openssl's own signatures:
                                 tools/test_firmware_signature.py)
  test_mdns_nsec/test_main.cpp   "no IPv6 address" in our own mDNS replies
  test_portal/test_main.cpp      Wi-Fi setup pages: hostile names, form checks, token, reasons,
                                 "Search again" limits, page sizes
  test_util/test_main.cpp        CRC-32, civil time, SHA-256/HMAC/PBKDF2 vectors, paced
                                 send (pieces and partial sends under one deadline),
                                 rests between flash writes,
                                 private-IPv4 ranges, certificate validity dates
  test_json/test_main.cpp        JSON reader/writer (malformed input, depth, escapes),
                                 weekday/addDays/HH:MM parsing
  test_reboot/test_main.cpp      scheduled reboot: window, DST, midnight, fresh boot, once a day
  test_backup/test_main.cpp      settings file round trip, every rejection path, rb_* keys,
                                 rule-domain normal form
```

Each `test_<area>` folder is a separate binary. Only folders starting `test_` are run.
PlatformIO doesn't compile `src/` for tests unless told to, so it needs no fakes.

## Run

```bash
pio test -e native                    # everything
pio test -e native -f test_cache      # one folder
pio test -e native -f test_dns -v     # verbose (shows each assertion)
tools/coverage.sh                     # tests + coverage -> coverage/index.html
```

Coverage (`[env:coverage]`, no sanitizers) uses `--coverage` and gcovr with
`--gcov-executable "xcrun llvm-cov gcov"` on macOS (wrapped in `tools/coverage.sh`;
run `tools/setup-dev.sh` once). Only `lib/core` is measured: `src/` needs hardware.

## Writing a test

```cpp
#include <unity.h>
#include "fakes/fake_clock.h"  // test/ is on the include path (-Itest)
#include "fakes/fake_random.h"
#include "fakes/mem_kv_store.h"
#include "sched/daily_scheduler.h"

using sched::DailyScheduler;

static FakeClock fakeClock;
static FakeRandom fakeRandom;
static MemKvStore kv;

void setUp() {
  fakeClock = FakeClock{};
  fakeRandom = FakeRandom{};
  kv = MemKvStore{};
  fakeClock.setSynced(true);
}
void tearDown() {}

static void test_runs_once_at_2am_local() {
  kv.setU32(DailyScheduler::kLastSuccessKey, 20261014);  // ran yesterday
  sched::ScheduleConfig config;                          // 02:00
  config.maxJitterMinutes = 0;
  DailyScheduler s(config, fakeClock, kv, fakeRandom);
  fakeClock.setLocal(2026, 10, 15, 1, 59, 0);  // FakeClock: UTC+05:30
  TEST_ASSERT_FALSE(s.due());
  fakeClock.advanceSeconds(60);
  TEST_ASSERT_TRUE(s.due());
  s.markSuccess();
  TEST_ASSERT_FALSE(s.due());  // no double run
}

int main(int, char**) {
  UNITY_BEGIN();
  RUN_TEST(test_runs_once_at_2am_local);
  return UNITY_END();
}
```

Python tests in `tools/` (`python3 -m unittest discover -s tools -p 'test_*.py'`) guard
the web pages and rules for `src/` that no native test can see (`test_web_pages.py`), the
blocklist builder with its limits against `format.h` and `partitions_16MB.csv`
(`test_build_blocklist.py`), the published lists (`test_site_lists.py`), the update manifest
(`test_make_update_json.py`), the board test tools (`test_board_tools.py`), and that the paths named in CLAUDE.md
and the skills exist (`test_docs_paths.py`).

## Fuzzing

`tools/fuzz.sh <target> <seconds>` runs a libFuzzer target from `fuzz/`. Apple clang has no libFuzzer:
`brew install llvm` (the script finds it), or Docker `ubuntu:24.04` with `clang`. A harness must not
pass a null pointer, not even with length 0 (UBSan flags `memcpy(dst, nullptr, 0)`); the transports
never do.

## Testing code in src/

`src/` can't be compiled natively, so put the **decision** in `lib/core` as a small
pure function or class and keep only the I/O in `src/`: e.g. `dns::decidePolicy()`
(AppPolicy), `diag::otaVerdict()` (rollback), `clients::InFlightLimiter` and
`util::sendAllWithDeadline()` (DnsService), `util::HeldLock`, `util::UploadLimit` and
`util::WritePacer` (uploads), `util::certValidity()` (TlsStream). A
change in `src/` that has no such seam needs one before its fix.

## Adding a fake

1. Find the interface in `lib/core/hal/` (e.g. `IHttpClient`).
2. Add `test/fakes/fake_<thing>.h`: header-only, records calls, returns scripted
   results (queue of responses, injectable errors).
3. Keep fakes dumb. Logic under test belongs in `lib/core`.

## Make sure a test can fail

For bug fixes and security fixes, break the fixed line on purpose (keep it
compiling: `-Werror` turns an unused variable into a build error that looks like
`ERRORED`), confirm the new test fails, then restore. Several tests in this repo were
strengthened this way.

## Pitfalls

- Use `TEST_ASSERT_EQUAL_HEX8_ARRAY` for packet bytes, so failures show a diff.
- Build DNS test packets with helpers in `test/fakes/dns_builder.h`, not hand-typed
  hex, except for deliberately malformed packets.
- The native env compiles with `-Wall -Wextra -Werror`, so warnings fail the test.
- If a test needs a static/global, reset it in `setUp()`; tests in one binary share
  state.
- Don't name test globals `clock`, `time` or `random`: they collide with libc
  functions on macOS. Use `fakeClock`, `fakeRandom`. Never name anything `unix`: it
  is a predefined macro on the host compilers.
- `for (x : {a, b})` needs `<initializer_list>`: Apple's headers bring it along, GCC's on CI don't
  (`tools/test_includes.py` checks).
- `FakeTransport` reports an inbox entry bigger than the receive buffer as
  `IoStatus::kTooBig` with its ID, like the real DoT/DoH transports.
- A health test that relies on N stuck queries making N failures no longer holds:
  silence counts once per upstream per `hedgeAfterMs`. Lower `failuresToDown`
  instead.
- Native tests run under AddressSanitizer + UBSan. An out-of-bounds read shows up
  as `ERRORED`; run `pio test -e native -f <test> -v` to see the ASan report.
