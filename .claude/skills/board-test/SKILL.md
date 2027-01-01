---
name: board-test
description: Test a build on a real board without losing its owner's settings. Use when a change needs checking on hardware - backing up and restoring settings, flashing a test build, comparing DNS latency and memory between builds, load tests, the Wi-Fi setup and BOOT reset, or going back to an older release and forward again.
---

# Testing on a real board

The board usually serves a household: every restart stops DNS for about 10 s, and a reset or a
hanging build for minutes. Ask before a test that takes it down, and end with the owner's
settings, list and firmware. Run one test at a time: two spoil each other's numbers.

What no backup brings back: every restart clears the query log and today's lists of devices and
blocked names, and test lookups stay in the owner's hourly charts for 8 days. Say so when you ask.

Ports and flashing: skill `build-flash`. Logs, crashes and memory: `debugging`.

## Login and secrets

- The scripts read the login from a netrc file outside the repository, mode 600:
  `machine <host> login admin password …`. Pass its path to `curl --netrc-file`; never print
  it, and never put a password on a command line. `<host>` must be spelled as in the URL.
- `GET /api/health` needs no login: use it to wait and to compare.
- Settings exports hold device names, addresses and rules: keep them out of the repository and
  out of reports. The same goes for serial logs (Wi-Fi name, setup code) and for your own builds:
  they contain `src/secrets.h`. Give away only what `release.yml` built.

## Every test on the board

1. **Back up** into a new folder per test, outside the repository, so that a second run never
   replaces the first backup:

   ```bash
   curl -sS --fail-with-body -D - --netrc-file <netrc> http://<host>/api/settings/export -o settings-before.json
   ```

   Only a `200` without a header `X-Not-Exported` (which names what is missing) is a full backup;
   after an error the file holds the message. Never in it (ARCHITECTURE.md §8.1): passwords, Wi-Fi,
   static IP, an uploaded blocklist, rules and rewrites with an end, counters. So also:
   - note `build` and `crashCount` (`/api/health`), `blocklist.source` and `entries`
     (`/api/stats`), and `ip_mode`, `ip_addr`, `ip_mask`, `ip_gw` (`/api/config`);
   - `blocklist.source` is `uploaded`? The board can't give that list back: get the file from the
     owner first, or leave the list alone. v0.10.0 doesn't have this field: ask the owner whether they
     uploaded a list, and compare only `entries`;
   - does the running image bring the Wi-Fi or the password from `src/secrets.h`? Ask the owner, or
     look in the serial log (opening the port restarts the board) for the line
     `WiFi: connecting to "…" (secrets.h)` instead of `(provisioned)`. If so, a release or a build with
     placeholders, as in a fresh worktree, finds no Wi-Fi: DNS is down and an open setup network is
     up until the rollback after 10 minutes, and after a USB flash until somebody finishes the setup.
     For the password the line is `[setup] Dashboard password: WEB_PASS from src/secrets.h`. Then such
     an image is kept, but the old login no longer works: only the setup code on the serial console
     does, and step 4 fails. Use a build with the same `secrets.h`, or a test board;
   - have the image that runs now as a file (a release download or a copy of the build). The next
     `pio run` replaces the one in `.pio/`.

2. **Flash over Wi-Fi** and wait for the verdict:
   `python3 tools/board_update.py <host> <netrc> .pio/build/esp32s3/firmware.bin --unsigned` (a release: without
   `--unsigned`, so that its signature is checked). "Uploaded"
   is not enough: a new image is on trial for a minute and can still be rolled back.
3. Test. Check that `build` in `/api/health` is the commit you mean; `+dirty` = uncommitted changes.
4. **Flash the owner's image back** with the same tool: `--unsigned` for an own build or v0.10.0 and older,
   `--older` for a later release that is older than what runs, `--other-key` if the signing keys changed in between. A new static IP must be confirmed by a login
   first (see the BOOT reset below), or the restart ends its trial.
5. **Restore the settings**:

   ```bash
   curl -sS --fail-with-body --netrc-file <netrc> -H 'X-Requested-With: adblock' \
     -F f=@settings-before.json http://<host>/api/settings/import
   ```

   Read the answer: it names what was not saved. The board may restart. Export again as
   `settings-after.json` and compare everything but `firmware`, `hostname` and `exported`. The
   hostname and a static IP are never imported: set them again if the test changed them. Rules and
   rewrites with an end stay: remove those the test made.

6. **Restore the list** if the test uploaded one, or daily updates stay off. Back to the URL's list
   (an owner's own file: upload it again):

   ```bash
   curl -sS --fail-with-body --netrc-file <netrc> -H 'X-Requested-With: adblock' \
     -X POST http://<host>/api/blocklist/update
   ```

   Wait until `blocklist.source` and `entries` in `/api/stats` are as before, give or take a day's
   changes.

7. Check `/api/health`: `ok`, `issues`, `build`, and `crashCount` as noted.

## What to compare

`python3 tools/dns_latency.py <board-ip> dns-old-1.json`, then `dns-new-1.json` on the new build. It
never overwrites a file.

- **Lost** lookups: none without load. **p50 / p95 / max** of blocked, cached and forwarded names.
- Repeat in turns (old, new, old): the median of one build went from 6 to 14 ms and back on the
  same evening, from Wi-Fi alone. Without the repeat it looked like a slower build.
- `heapMin` (lowest since the start, so compare after the same actions) and `heapBlock` (largest
  free block; what a TLS session needs: ARCHITECTURE.md §11). `psramFree` after large lists.
- `crashCount` must not rise (the self-test below adds 2). `restart` in `/api/stats` says why the
  board last restarted.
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

The last one flashes the self-test build, then `.pio/build/esp32s3/firmware.bin`: your build, not the
owner's. Interrupted? Then the self-test build is still on the board: flash another one. It
restarts after 20 s without a sign of life from the web task (else 10 min): no very large uploads
to it.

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
  two minutes ahead, and allow up to 10 min of random delay. Then restore both; the board does
  one extra "not modified" check afterwards. A zone that is already in tomorrow would skip
  tomorrow's run. A planned restart (`rb_mode`) follows the time zone too.

## USB

Keep the cable in for builds that may hang: Wi-Fi is no way back then. `pio run -t upload` also
writes a fresh otadata (`boot_app0.bin`), so slot `app0` runs. That image is not on trial: no
rollback.

`esptool write-flash` of the app alone doesn't touch otadata. Writing to the slot that isn't
active changes nothing visible, so read the active slot first (skill `debugging`) and **stop if
`read-flash` fails**: an old `ota.bin` left in the folder names the wrong slot. `app0` is at
0x10000, `app1` at 0x410000; never write `factory.bin` there, it belongs at 0x0.

## Wi-Fi setup and the BOOT reset

This erases Wi-Fi, static IP and dashboard password (ARCHITECTURE.md §8.4) and takes DNS down until the
setup is finished: only with the owner's consent and USB connected. Lists, rules and names stay.
Before you start:

- the owner's Wi-Fi password and dashboard password are in files the script reads (never printed).
  Set that same dashboard password again, or agree on a new one, or the owner is locked out;
- the static IP from the backup steps is noted: devices ask the blocker at that address;
- the running image has no Wi-Fi or password from `src/secrets.h`: they count again after the reset.
  With a Wi-Fi built in there is no setup page, and the only way in may be the setup code on the
  serial console. Then don't do this test on that board, unless the owner agrees to move to a release
  image: flash it over USB and finish the setup page at once;
- the setup network is open and unencrypted: both passwords can be read nearby while they are sent.
  Tell the owner, or use a test network and password.

1. No hands needed: over the serial port DTR alone is the BOOT button, RTS alone the reset. Open the
   port with both off (that restarts the board once), wait until it answers DNS, then
   `dtr = True` for 11 s and `False`. It acts on release, between 10 and 30 s.
2. The log prints `Join open network "S3-AdBlock-XXXX"`. On a Mac:
   `networksetup -setairportnetwork <wifi-device> <name>`, repeat until it has an address from the board.
   The Mac has no internet from here on: prepare everything before.
3. The pages are plain forms on the board's address (the Mac's router now): `/wifisave`
   (`x` = name in hex, `p`), `/password` (`k` = token from the page, `n`, `r`), then a short press
   (DTR for 0.4 s) and `/wait?k=…`. Nothing may be saved before the press. Close the serial port
   carefully: a DTR pulse of 50 ms to 3 s counts as the press.
4. Way back: `networksetup -removepreferredwirelessnetwork <wifi-device> S3-AdBlock-XXXX` (never the
   home network's name), Wi-Fi off and on. Do it in a `finally`, or a failed test leaves the Mac
   without internet.
5. Until now the board has an address from DHCP, perhaps another one than before. A static IP before?
   Set it again (`POST /api/config`), then **log in on the dashboard at that address within 10
   minutes**, or the board goes back to DHCP. Only `/api/login` counts, not a `curl` with the netrc
   file. Do this before you flash the owner's image back.

With `btn_pause` on, a DTR pulse of 50 ms to 1.5 s also pauses ad blocking for everybody. Turn it off, or end
the pause (`POST /api/blocking/resume`), before other tests.

A script can't check phones' setup windows, a real finger on the button, or an open twin network.

## Two blockers

`tools/follow_board.py` runs a simulated second blocker (`tools/sim_board`) on this computer against the
board, first with the board as the main one, then as the follower:

```bash
python3 tools/follow_board.py <host> <netrc> <new-folder-1> main
python3 tools/follow_board.py <host> <netrc> <new-folder-2> follower
```

`--rules 1000` adds that many long block and allow rules on the main side for a while and prints the time
of the copy and the memory. It saves the board's settings in the folder first and compares them at the end. `follower` needs port 80 of
this computer to be reachable (macOS asks for the firewall), and it replaces the board's settings with the
simulated board's copy of them, then imports the file again. The board should not restart. Ctrl-C,
SIGTERM and a closed terminal still put the board back first; wait for it. After a `kill -9`, a crash of
the computer or a failed cleanup do it by hand, **in both roles**: `POST /api/follow/key/remove` (main) or
`POST /api/follow/stop` (follower), then import `settings-before.json` from the folder (step 5 above). In the
main role, too, the board may still have the test's rules.

## The last release and back

For every change to stored data, after the backup and only if no Wi-Fi or password comes from
`src/secrets.h` (step 1): flash `firmware-esp32s3-vX.Y.Z.bin` of the last release
(`gh release download`), look at rules, bans, rewrites and settings, change one of each, then flash
the new build again. Something gets lost on the way (README, _Device names and bans_ and
_DNS rewrites_), so the restore steps above belong to it.

## The dashboard's update offer without a release

Build with a local update site, `PLATFORMIO_BUILD_FLAGS='-DUPDATE_BASE_URL=\"http://<mac-ip>:8765/\"'`
(the page's CSP allows only that address). Serve `update.json`
(`tools/make_update_json.py`, with a higher version) and `firmware-esp32s3.bin` from there with
`Access-Control-Allow-Origin: *`; `python3 -m http.server` doesn't send that header. Flash the
owner's image afterwards: a board left with this build never finds a real update.
