---
name: board-test
description: Test a build on a real board without losing its owner's settings. Use when a change needs checking on hardware - backing up and restoring settings, flashing a test build, comparing DNS latency and memory between builds, load tests, the Wi-Fi setup and BOOT reset, or going back to an older release and forward again.
---

# Testing on a real board

The board usually serves a household: every restart stops DNS for about 10 s, and a reset or a
hanging build for minutes. Ask before a test that takes it down, and end with the owner's
settings and a normal build. Run one test at a time: two spoil each other's numbers.

Ports and flashing: skill `build-flash`. Logs, crashes and memory: `debugging`.

## Login and secrets

- The scripts read the login from a netrc file outside the repository, mode 600:
  `machine <host> login admin password …`. Pass its path to `curl --netrc-file`; never print
  it, and never put a password on a command line. `<host>` must be spelled as in the URL.
- `GET /api/health` needs no login: use it to wait and to compare.
- Settings exports hold device names, addresses and rules: keep them out of the repository and
  out of reports. The same goes for serial logs (Wi-Fi name, setup code).

## Every test on the board

1. **Back up.** `curl -fsS --netrc-file <netrc> http://<host>/api/settings/export -o before.json`.
   Not in the file (ARCHITECTURE.md §8.1): passwords, Wi-Fi, static IP, an uploaded blocklist,
   rules and rewrites with an end, counters. Note the running `build`, `crashCount` and
   `blocklist.source` (`/api/stats`) too.
2. **Flash over Wi-Fi** and wait for the verdict:
   `python3 tools/board_update.py <host> <netrc> .pio/build/esp32s3/firmware.bin`. "Uploaded"
   is not enough: a new image is on trial for a minute and can still be rolled back.
3. Test. Check that `build` in `/api/health` is the commit you mean; `+dirty` = uncommitted changes.
4. **Restore**: `curl -fsS --netrc-file <netrc> -H 'X-Requested-With: adblock' -F f=@before.json
http://<host>/api/settings/import`. Export again and compare everything but `firmware`,
   `hostname` and `exported`. An import doesn't end timed rules and rewrites: remove those the
   test made.
5. Flash the normal build back and check `/api/health`: `ok`, `issues`, and `crashCount` as before.

## What to compare

`python3 tools/dns_latency.py <board-ip> before.json`, then the same on the new build.

- **Lost** lookups: none without load. **p50 / p95 / max** of blocked, cached and forwarded names.
- Repeat in turns (old, new, old): the median of one build went from 6 to 14 ms and back on the
  same evening, from Wi-Fi alone. Without the repeat it looked like a slower build.
- `heapMin` (lowest since the start, so compare after the same actions) and `heapBlock` (largest
  free block; a TLS session needs about 45 KB of internal RAM). `psramFree` after large lists.
- `crashCount` must not rise. `restart` in `/api/stats` says why the board last restarted.
- A blocked name answers NOERROR with `0.0.0.0`, never NXDOMAIN. So does **every** name for a banned
  device (EDE 17 instead of 15): is your own computer banned, or is the name blocked?

## Load, with DNS running

```bash
python3 tools/dns_load.py <ip> 60000 70      # mixed load, flags silences (restarts)
python3 tools/http_stall.py <ip> 40 trickle  # slow HTTP client; also stall, slowread: "no restart"
python3 tools/audit_board_check.py <ip>      # limits a LAN host could push: TCP/53, bodies, uploads
pio run -e esp32s3 && pio run -e esp32s3_selftest
python3 tools/selftest_board.py <host> <netrc>   # every hang ends in a restart with its reason
```

The last one flashes the self-test build, then the normal one. That build restarts after 20 s
without a sign of life from the web task (else 10 min): no very large uploads to it.

Test a change that writes to flash, takes a lock or allocates while something asks DNS. Cases that
found bugs:

- upload a list of 880,000 names, twice (the first is still on flash), about 100 s each;
- import 2 × 1000 rules of ~200 characters (11 to 13 s), **then restart**: what fills internal RAM
  only shows at the next start;
- export right after a restart; upload during a running update; drop a connection mid-upload.

Measured values to compare with: ARCHITECTURE.md §4.2, §8.1 and §11.

## Restarts and the daily update

- Restart the board when saved: hostname, IP address, and what changes DNS (upstreams, DoH, plain
  fallback, padding, AD, blocked TTL, canaries, private reverse; `config::requiresRestart()`).
  Time zone, log levels, reboot schedule and blocklist time apply live. Restarts end browser sessions.
- The daily list update without waiting for 02:00: it runs once per local day, so set a time zone in
  which today has no recorded run yet (`<-10>10` is on yesterday's date until 10:00 UTC), the time
  two minutes ahead, and allow up to 10 min of random delay. Then restore both. A zone that is
  already in tomorrow would skip tomorrow's run.

## USB

Keep the cable in for builds that may hang: Wi-Fi is no way back then. `pio run -t upload` also
writes a fresh otadata (`boot_app0.bin`), so slot `app0` runs. That image is not on trial: no
rollback.

`esptool write-flash` of the app alone doesn't touch otadata. Writing to the slot that isn't
active changes nothing visible, so read the active slot first (skill `debugging`) and **stop if
`read-flash` fails**: an old `ota.bin` left in the folder names the wrong slot.

## Wi-Fi setup and the BOOT reset

This erases Wi-Fi, static IP and dashboard password (ARCHITECTURE.md §8.4) and takes DNS down until the
setup is finished: only with the owner's consent, their Wi-Fi password at hand (in a file the script
reads, never printed) and USB connected. Lists, rules and names stay.

1. No hands needed: over the serial port DTR alone is the BOOT button, RTS alone the reset. Open the
   port with both off (that restarts the board once), wait until it answers DNS, then
   `dtr = True` for 11 s and `False`. It acts on release, between 10 and 30 s.
2. The log prints `Join open network "S3-AdBlock-XXXX"`. On a Mac:
   `networksetup -setairportnetwork <wifi-device> <name>`, repeat until it has an address from the board.
   The Mac has no internet from here on: prepare everything before.
3. The pages are plain forms on the board's address (the Mac's router now): `/wifisave`
   (`x` = name in hex, `p`), `/password` (`k` = token from the page, `n`, `r`), then a short press
   (DTR for 0.4 s) and `/wait?k=…`. Nothing may be saved before the press.
4. Way back: `networksetup -removepreferredwirelessnetwork <wifi-device> <name>`, Wi-Fi off and on. Do
   it in a `finally`, or a failed test leaves the Mac without internet.

A script can't check phones' setup windows, a real finger on the button, or an open twin network.

## The last release and back

For every change to stored data: flash `firmware-esp32s3-vX.Y.Z.bin` of the last release
(`gh release download`), look at rules, bans, rewrites and settings, change one of each, then
flash the new build again. What may get lost is in the README (_Device names and bans_, _DNS rewrites_).

## The dashboard's update offer without a release

Build with a local update site, `PLATFORMIO_BUILD_FLAGS='-DUPDATE_BASE_URL=\"http://<mac-ip>:8765/\"'`
(the page's CSP allows only that address). Serve `update.json`
(`tools/make_update_json.py`, with a higher version) and `firmware-esp32s3.bin` from there with
`Access-Control-Allow-Origin: *`; `python3 -m http.server` doesn't send that header.
