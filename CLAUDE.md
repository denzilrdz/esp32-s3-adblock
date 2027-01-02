# CLAUDE.md

Pi-hole-style DNS ad blocker for the **ESP32-S3 N16R8** (16 MB flash, 8 MB octal
PSRAM). It answers blocked names locally (0.0.0.0 / :: / NODATA), forwards the rest
over DNS-over-TLS (Cloudflare, Quad9) with DoH and optional plain-UDP fallback, caches
answers in PSRAM, and refreshes its blocklist daily at 02:00 local time. Fork of
M-Abozaid/esp32-c3-adblock (MIT). **Read [docs/ARCHITECTURE.md](docs/ARCHITECTURE.md)
before changing core logic or tasks.** User docs: README.md, docs/ROUTER_SETUP.md,
docs/HOME_ASSISTANT.md.
Built by [Denzil Rodrigues](https://denzilrodrigues.dev/): README, install page, demo and dashboard
link there; keep these links when you change those pages.

## Hardware and environments

| Env                | Board                     | Notes                                                                |
| ------------------ | ------------------------- | -------------------------------------------------------------------- |
| `esp32s3`          | esp32-s3-devkitc-1, N16R8 | **the only firmware target**; `qio_opi`, 16 MB, PSRAM                |
| `esp32s3_selftest` | the same                  | adds hang hooks for `tools/selftest_board.py`; never released        |
| `native`           | host (macOS/Linux)        | Unity tests for `lib/core`, ASan + UBSan                             |
| `coverage`         | host                      | tests with `--coverage`, no sanitizers (used by `tools/coverage.sh`) |

Framework: Arduino-ESP32 **3.3.12** on **ESP-IDF 5.5.5** with mbedTLS 3.6, from the
community [pioarduino](https://github.com/pioarduino/platform-espressif32) platform
(release `55.03.312-1`, pinned by URL in `platformio.ini`). Check APIs against those
versions, not Arduino 2.x / IDF 4.4 docs.

## Commands

```bash
tools/setup-dev.sh                       # once: uv sync (.venv from uv.lock) + git hooks
cp src/secrets.example.h src/secrets.h   # once: first-boot defaults (gitignored)
pio run -e esp32s3                       # build firmware
pio run -e esp32s3 -t upload             # flash over USB
pio device monitor -e esp32s3            # serial monitor (115200, exception decoder)
pio test -e native                       # all native unit tests
pio test -e native -f test_dns           # one test folder
tools/coverage.sh                        # native tests + coverage -> coverage/index.html
tools/format.sh [--check]                # clang-format (C/C++) + black (Python)
npx --yes prettier@3.6.2 --write "**/*.{md,yml,yaml,json,html}"   # docs, workflows, JSON, installer
uvx --from shfmt-py==3.12.0.2 shfmt -w tools/*.sh                   # shell scripts (.editorconfig)
tools/lint.sh                            # clang-tidy on lib/core (.clang-tidy)
tools/fuzz.sh [target|all] [seconds]     # libFuzzer targets in fuzz/ (Linux clang / brew llvm)
.venv/bin/zizmor --persona=auditor .github/ && .venv/bin/actionlint   # workflow lint
python3 tools/firmware_signature.py keys # are the public signing keys set? (check <file> <vX.Y.Z> = a release)
tools/make_factory.sh                    # merged image flashable at 0x0 (after a build)
python3 tools/build_blocklist.py out.bin # build a format-v2 blocklist (stdlib only)
python3 tools/site_lists.py out/ --rebuild   # the three published lists + lists.json (downloads the sources)
python3 tools/make_update_json.py fw.bin vX.Y.Z update.json   # dashboard update manifest
python3 tools/make_changes_json.py CHANGELOG.md vX.Y.Z changes.json   # the dashboard's "What's new"
python3 tools/build_demo.py out/demo 0.5.0   # Pages dashboard demo (src/web/page/ + installer/demo/api.js)
gh workflow run pages.yml                # redeploy the Pages site (installer/ on main + latest release)
python3 tools/sim_board/build.py          # a simulated second blocker for this computer (--state <folder>)
python3 tools/follow_board.py <host> <netrc> <new-folder> main|follower   # it against a real board
python3 -m unittest discover -s tools -p 'test_*.py'   # tool + web page tests
```

`pio` is `.venv/bin/pio` (pinned 6.2.0); a Homebrew one breaks when Homebrew's Python moves
on. Flashing and ports: skill `build-flash`; tests on a real board: skill `board-test`.

## Layout

```
lib/core/      portable C++17 logic, NO Arduino/IDF headers (tested natively)
  dns/ blocklist/ rules/ cache/ upstream/ sched/ update/ config/ follow/ auth/ help/ clients/ family/ diag/ portal/
  hal/ util/     (portal/ = the Wi-Fi setup pages, ARCHITECTURE.md §9.1)
src/           ESP32-only: main.cpp (composition root), platform/ (HAL impls: TLS,
               transports, LittleFS, NVS, HTTP), tasks/ (DNS service tasks),
               app/ (blocklist manager, clients, DNS rewrites, chart history, DNS policy),
               web/ (dashboard REST API, page/ (dashboard sources, embedded gzipped by
               tools/embed_page.py), Wi-Fi setup portal; skill web-ui)
test/          Unity tests: test/test_<area>/test_main.cpp, fakes in test/fakes/
fuzz/          libFuzzer targets for lib/core parsers (fuzz.yml; seeds from make_seeds.py)
tools/         blocklist, site and factory image builders, checks, board tests, test_*.py
installer/     browser installer + 404 (esp-web-tools pinned by SHA-512), deployed by CI;
               demo/api.js = simulated device for the dashboard demo (site/demo/)
signing/       public keys for signed updates; private ones never come near the repository
docs/          ARCHITECTURE.md, DESIGN.md (look, parts and words of the pages), ROUTER_SETUP.md, HOME_ASSISTANT.md
.github/       CI (build.yml), release.yml (v* tags), pages.yml (manual Pages redeploy),
               blocklist.yml (daily), fuzz.yml (weekly + PRs on lib/core), scorecard.yml,
               codeql.yml (SAST; replaces CodeQL default setup, which must stay off)
.claude/skills/ task playbooks (list at the end)
```

## Coding rules

- C++17 (`-std=gnu++17`), no exceptions in our code (status enums/structs), no RTTI.
- Naming: `PascalCase` types, `camelCase` functions/variables, `kPascalCase`
  constants, `member_` trailing underscore, `snake_case` file names. Format with
  `tools/format.sh` (clang-format, 110 columns).
- `lib/core` must not include `Arduino.h`, FreeRTOS, lwIP or ESP-IDF headers. Hardware
  goes behind interfaces in `lib/core/hal/`; inject dependencies through constructors,
  no new globals.
- **DNS hot path** (`dns_io`/`dns_tcp`, policy, blocklist lookup, cache lookup): no
  heap allocation, no `String`, no blocking calls, no flash writes, no per-query
  logging above DEBUG. That includes **locks the hot path takes**
  (those of `clients::DeviceStore` and `rules::RewriteStore`, the cache mutex, the locks of the
  query log and of the chart counters, which are leaves: take nothing inside them): never hold one
  across file I/O, logging (a UART line blocks ~9 ms) or allocation. Copy under the
  lock, release, then write/log (`RewriteStore::write()`), or save a copy
  first and apply it after (`DeviceStore::toggleBan()`). Small files on flash go through
  `util::SafeFile` (verified, survives a power cut, rests between writes: it sleeps).
- **Anything one LAN host can drive needs a total bound**, not just a per-call
  timeout: a client trickling bytes resets per-call timeouts forever (TCP/53 replies:
  `util::sendAllWithDeadline`; pages: `util::sendWithDeadline`). Shared pools get a
  per-client share (`clients::InFlightLimiter`), loops over network input a batch cap
  plus a yield (`dns_io`).
- Large buffers (blocklist, cache, pending pool) go in PSRAM (`platform::allocLarge`).
  Never PSRAM for task stacks, DMA buffers, or anything touched with the flash cache
  disabled.
- RAII for sockets, TLS sessions, files, PSRAM buffers and mutexes.
- Every blocking call in a watched task needs a timeout < 5 s (task watchdog). Feed it
  with `platform::feedWatchdog()` (`src/platform/watchdog.h`), which skips tasks that
  aren't subscribed (IDF 5 logs an error otherwise). The `web` task is deliberately
  unwatched at idle priority (WebServer busy-waits; ARCHITECTURE.md §4.3): never raise
  its priority. A scope that can't feed (esp_http_client) uses `platform::WatchdogPause`
  plus its own overall deadline. Whatever the hardware watchdog can't see needs a
  software one (`diag::LivenessMonitor` in main.cpp, table in ARCHITECTURE.md §4.3).
- One task per socket (our ownership rule). The prebuilt lwIP has
  `LWIP_NETCONN_FULLDUPLEX 1` and ESP-IDF sockets are thread-safe, but one owner per
  socket keeps lifetimes simple: never `vTaskDelete()` a task blocked in
  `select()`/`recv()` (one exception: `util::UploadLimit` shuts a slow upload's socket down
  for reading, under a lock).
- `-Wall -Wextra` must stay clean (src/ and lib/core); native tests use `-Werror`.

## Testing rule

Every feature or bug fix comes with native tests in `test/` (use fakes behind the HAL
interfaces; skill `native-tests`). `pio test -e native` must pass before every
commit. Hooks (`.pre-commit-config.yaml`), each only when files it covers changed: pre-commit =
secrets guard, format check, native tests, tool tests, workflow lint; pre-push = clang-tidy +
esp32s3 firmware build. No hook runs prettier or shfmt: run them yourself.

## Git rules

- `main` takes no direct pushes (ruleset, no bypass): work on a branch and open a PR;
  it merges by squash once `quality`, `firmware (esp32s3)` and CodeQL pass, with
  signed commits and linear history. Small, focused commits; Conventional Commits
  (`feat:`, `fix:`, `test:`, `docs:`, `chore:`, `ci:`, `refactor:`, `build:`).
- All commits and tags are GPG-signed. Never skip signing or hooks.
- Never change global git config. Never force-push without asking. Ask before pushing.
- Never commit `src/secrets.h` or any real password, key, or token.
- The code comes from M-Abozaid/esp32-c3-adblock (unrelated history: cherry-pick, don't
  merge). Fetch it with `--no-tags`: its `blocklist` tag has the same name as ours.
- Add user-visible changes to `CHANGELOG.md` under `[Unreleased]`.
- When you learn a new command, gotcha, or convention, update this file or the
  relevant skill in the same commit.
- **This file and the skills are reviewed like code**, by someone other than their author: each
  statement against the code it describes, not only the wording. Say things in one place.
  `tools/test_docs_paths.py` checks that the files and skills they name exist.

## Gotchas

- **Octal PSRAM:** `board_build.arduino.memory_type = qio_opi` (quad flash, octal
  PSRAM). `opi_opi` boot-loops the N16R8. GPIO 35–37 belong to the PSRAM.
- **ESP32-S3 only** (needs PSRAM + 16 MB flash). Don't add other chips or a no-PSRAM
  path back.
- **Partition table:** `partitions_16MB.csv`. The
  LittleFS partition stays labelled and typed `spiffs` (`LittleFS.begin()` looks for
  that label; changing it wipes the list). Changing offsets wipes data and needs a
  USB flash.
- **Small mallocs fill internal RAM first:** `malloc`/`new`/`String`/`std::vector` blocks up
  to 4 KB never go to PSRAM while internal RAM is left, and nothing is reserved for drivers.
  2 × 1000 long rules as Strings hung the next boot in `WiFi.mode()`. Data that grows with
  user input is one block from `platform::kLargeMemory` (`util::Block`, `rules::RuleList`),
  never one object per entry; hand out a `RuleListPtr` instead of a copy.
- **Never format storage unasked:** no `LittleFS.begin(true)`. `diag::openStorage()` decides
  (ARCHITECTURE.md §8.5), and `storage_ == false` in `BlocklistManager` must leave NVS alone.
- **mbedTLS buffers are internal RAM only** (prebuilt libs; sizes in
  ARCHITECTURE.md §11). The forwarder keeps at most 2 (`maxTlsConnections`); the 02:00 blocklist
  download briefly adds a third: watch `heapBlock` in `/api/stats` before adding any.
- **Build id:** `tools/fw_build_info.py` (pre-script) writes `fw_build.h` (`FW_BUILD`,
  short git commit, `+dirty`) into the build dir; only `main.cpp` includes it.
- **Upstream TLS** (tickets, health, timing): read the skill `upstream-resolvers` first.
- **mbedTLS doesn't check certificate dates** (`MBEDTLS_HAVE_TIME_DATE` off; it lets
  DoT work before NTP). `TlsStream` checks them after the handshake once the clock is
  synced; any new date check must also wait for sync.
- **UDP socket buffers only 6 datagrams** (`LWIP_UDP_RECVMBOX_SIZE`), the DNS port 16
  (`platform::growUdpMailbox()`, ARCHITECTURE.md §4.1), so the DNS receive task must never
  block. It uses lwIP's private structs: a new ESP-IDF version stops the build until the list
  in `udp_mailbox.cpp` has been checked.
- **Only 16 lwIP sockets in total**: budget in ARCHITECTURE.md §11 before adding one.
  Connections queued in a listen backlog count too (lwIP allocates their netconn
  before `accept()`, from the SYN on): TCP/53 listens with 1, the web server is cut
  from 4 to 2 (`platform::setListenBacklog()`; 1 made a browser's second parallel
  request wait 1 s for a SYN retry, measured on the board).
- **Arduino WebServer buffers a whole non-multipart POST body** (any size, unknown
  URLs too) before a handler runs. Register routes with `Dashboard::route()`
  (`web/bounded_route.h`, 413 above 8 KB), never `server.on()`/`onNotFound()`
  (`tools/test_web_pages.py` checks). Multipart field values are still unbounded in
  the library (ARCHITECTURE.md §9). Multipart "done" handlers must re-check their own
  request (`uploadDoneAllowed()`): the upload callback only runs for file parts.
- **The board can't TCP-connect to its own Wi-Fi address** (times out; measured): talk
  to itself over `127.0.0.1` (the OTA dashboard self-check, the DNS wake sockets).
- **Flash erases stall both cores:** a loop that writes more than a few 4 KB blocks must
  go through `util::WritePacer` (sleeps as long as the writes took), or it starves core 1
  until the task watchdog restarts the board (happened with a 3.8 MB upload). Long reads
  need a callback that blocks (`listProgress()`), and a lock held across either is a
  `platform::LongLock`: a held `Mutex` keeps an inherited priority until it is released.
- **Raw lwIP core calls** (e.g. `etharp_find_addr`) only via `tcpip_callback`; socket calls are
  fine from any task (core locking is on). In a DNS task: `platform::ArpTable` (message
  allocated at boot, `tcpip_callbackmsg_trycallback`, short spin).
- **C hooks from Arduino** (`verifyRollbackLater`, …) need `extern "C"` to override.
- **CA bundle:** `#include <esp_crt_bundle.h>` (ESP-IDF's; core 3 has no Arduino copy).
  Roots are distrusted by exact common name in `util::kDistrustedRoots`, filtered out
  at boot (`platform::installTrustedCaBundle()`, before any TLS); the bundle buffer
  must outlive every TLS session (`esp_crt_bundle_set()` keeps the pointer). **Never
  call `esp_crt_bundle_attach` directly**: ESP-IDF's detach (esp-tls runs it when an
  `esp_http_client` connection closes) clears the global and the next plain attach
  reloads the built-in bundle, distrusted roots included. Use
  `platform::attachTrustedBundle` (also as `crt_bundle_attach`); a tools test checks.
- **Platform tools:** pioarduino keeps esptool 5 (`esptool`, dashed subcommands like
  `read-flash`) in `~/.platformio/penv/bin`, and writes `firmware.factory.bin` after
  each build (`tools/make_factory.sh` checks and copies it). First build downloads
  ~4 GB of packages.
- **Dashboard update check:** the browser fetches `update.json` + firmware from `UPDATE_BASE_URL`
  (GitHub Pages). The page's CSP allows only it and the check's names (ARCHITECTURE.md §5.10).
  Boards jump straight to the latest release, so one that older versions can't install over the
  air must raise `installer/min-update-from`. Trying it without a release: skill `board-test`.
- **A web install always clears NVS:** the factory image starts at 0x0 and fills the gap at
  0x9000 (NVS) with 0xFF, so Wi-Fi, password and settings go even without _Erase device_.
  LittleFS (rules, bans, rewrites, list) lies beyond the image and stays unless erased.
- **Signed updates** (ARCHITECTURE.md §9): `/api/firmware` refuses files without the project's signature unless
  the request says `?allow=unsigned`, for your own builds `tools/board_update.py … --unsigned`. A missing signature must never be the reason to skip the check, only a person's explicit choice. The trailer's format is written in
  `release.yml` and read in `lib/core/update/signature.cpp` and `tools/firmware_signature.py`: boards in use only
  know format 1. `FW_TARGET` (`platformio.ini`) is part of it: never change it for existing boards. Never make,
  ask for or read a private key: `tools/make_signing_keys.sh` is for the owner (skill `release`).
- **BOOT button = GPIO 0:** held during a reset the S3 starts its flashing mode, so recovery is
  a 10 s hold while the firmware runs (`platform::bootButtonHeld()`, acts on release). It clears
  Wi-Fi, static IP **and dashboard password** (`web::resetAccess()`, ARCHITECTURE.md §8.4); the
  dashboard's "Forget Wi-Fi" (`web::resetNetwork()`) keeps the password. Never call the first
  one for anything that comes over the network or the serial port. The setup after such a reset ends
  with a short press of BOOT (`portal::needsPress()`): `Flow` writes nothing before it.
  Serial tools drive the same pin through DTR: never act on a mere low level. A short press in
  `loop()` pauses blocking (`btn_pause`, `util::PauseButton`, ARCHITECTURE.md §8.6); in the setup it
  confirms (`takeShortPress()`): keep the two apart.
- **Status light** (`led`, `led_pin` 48 or 38 only): never `rgbLedWrite()`, it waits without a limit
  (`src/platform/status_light.cpp`), and never from the DNS tasks.
- **Static IP is tried, not trusted** (`config::StaticIpTrial`): only a dashboard login at the
  new address keeps it. Any new way to set `ip_*` must call `prepare()` before saving.
- **`loop()` stands still for minutes during a blocklist download.** What must happen within
  seconds (Wi-Fi recovery, the end of a timed allow rule) belongs in `superviseNetwork()`:
  4 KB stack, no flash writes, no `LongLock`.
- mDNS name: `s3adblock.local` (hostname setting); setup AP `S3-AdBlock-XXXX`.
- **mDNS and NSEC:** the component never says "no IPv6 address", so macOS waited 5 s for the name.
  `src/platform/mdns_nsec.cpp` adds that through a linker wrap (`tools/mdns_wrap.py`), which stops the
  build at any other mDNS library until the list in that file has been checked. Remove it once the
  component does it itself (espressif/esp-protocols issue #1151, PRs #1160, #1245, #1248).
- **UDP port 67 is the hotspot's:** ESP-IDF's DHCP server ignores a failed bind, so anything of ours there
  (`platform::LanListener`) runs as a station only. **No mDNS queries with the component**: its results grow in internal
  RAM without a limit; ask like `clients::DeviceFinder` (ARCHITECTURE.md §5.9).
- **Never switch on IPv6 on the station** (`enableIPv6`) without the points in ARCHITECTURE.md §14: the
  web server already listens on `::`.
- **First boot:** a placeholder/weak `WEB_PASS` never works. The Wi-Fi setup page asks for
  the dashboard password; with Wi-Fi from `secrets.h` there is no setup page, and the
  serial console prints a one-time setup code (log in as `admin` with it). ArduinoOTA stays off until
  `OTA_PASS` is real (10+ chars).
- **Dashboard login:** every `/api` route needs the session cookie from `POST /api/login`,
  or Basic Auth, except `GET /api/health` (fixed fields, `diag::writeHealthJson()`), login and
  logout. Three keys open nothing else, all off by default: the read-only key `/api/summary` and
  `/metrics`, the pause key `/api/pause`, the pairing key `/api/follow/pull`. `/` (the page shell), its script, its font and `/help` (off
  by default) are public. `RouteAccessTest` lists every route. Never send
  `WWW-Authenticate` (the browser pop-up would cover the page's login form).
- **No namespace `setup`:** Arduino.h declares `void setup()`, so code that includes it can't use
  one (the setup pages are `portal::`).
- **Read-only key** (`Access::kReadKey`): opens `GET /metrics` and `GET /api/summary`, never another
  route, and those never hold a device, name, address or setting (ARCHITECTURE.md §4.6). A changed
  metric or field needs `test/test_metrics/*.inc` and docs/HOME_ASSISTANT.md changed too.
- **Pause key** (`Access::kPauseKey`): opens `/api/pause` and nothing else, and nothing else opens that, not even a
  login (ARCHITECTURE.md §9). What it may ask for is in `lib/core/clients/pause_api.h`.
- **`WebServer::header()` and `arg()` return a `String` by value:** keep it in a variable before you
  hold a `const char*` into it. The compiler doesn't warn.
- **Restarts:** call `platform::restart("why")` (`src/platform/restart_info.h`), never
  `ESP.restart()`: the reason is kept in RTC memory and shown under _Settings → Technical details_.
  Planned ones go through `saveAndRestart()` (dashboard.cpp, main.cpp), which first saves the
  hourly totals (ARCHITECTURE.md §4.5) and the names it found (§5.9).
  One that somebody asked for must first ask `gHealth.restartAllowed()` (dashboard: `mayRestart()`),
  before it saves anything: during a new image's trial any restart undoes the update. List it in `PendingUpdateTest`.
- **OTA rollback** (`diag::otaVerdict()`): only 5 min in a row without Wi-Fi/DNS may roll a pending
  image back. Never let something any LAN host can block (the single web task) force
  a rollback: that is a downgrade attack. A boot-time `esp_timer` covers a hang in
  `setup()` and is stopped when `setup()` ends.
- **Randomness before Wi-Fi:** `esp_random()` is only pseudo-random until the radio
  runs; wrap early secrets in `bootloader_random_enable()/disable()` (setup code).
- **DNS replies echo the question exactly** (case too, DNS 0x20):
  `dns::writeQuestionName()`; matching, cache keys and upstream queries stay
  lowercase. Answers to CD=1 queries are never cached. An answer over 4 KB is
  `IoStatus::kTooBig`: SERVFAIL for that query, nobody blamed.
- **Blocklist limit 900k names** (`blocklist::kMaxListEntries`): live + download copies must fit
  LittleFS. A host the firmware newly depends on goes into the builder's `PROTECTED` set (skill
  `blocklist`).
- **"Is it working?" names** (ARCHITECTURE.md §5.10) are below `check.<host of UPDATE_BASE_URL>` and
  must resolve publicly: never move them to a reserved zone (.test, .internal), or Firefox with
  secure DNS shows "works" wrongly.
- **Answer check** (ARCHITECTURE.md §5.13): the cache holds the upstream's answer for everybody, and
  `policy_.refuses()` decides for each reply. Never cache or flush because of a decision. Test
  `rebind` from a LAN host (`dig @<board-ip> 10.0.0.1.nip.io`): the board's own lookups skip it.
- **A second blocker copies settings** (ARCHITECTURE.md §8.7): sort a new settings key into `kCopied` (then
  also into `kLater`, or followers with an older firmware refuse the whole copy) or `kOwn` (`lib/core/follow/copy.cpp`), and a new route that changes something into `LOCKED` (with
  `mayEdit()`) or `FREE` (`tools/test_web_pages.py`); tests fail until then. Keys, passwords and what makes
  a board itself (name, address, button, light) are never copied.
- **DNS rewrites** (ARCHITECTURE.md §5.7) run before the blocklist and skip the
  device's own lookups (127.0.0.1): test them from another LAN host. Replies they build must
  keep AD clear and answer the client's question, not the alias target's.
- **Rules with `*`** (`blocklist::Pattern`, ARCHITECTURE.md §6.1): every lookup passes them and strangers choose the
  names, so their work must stay linear in the name: no regular expressions, no search that tries each place again.
  The page (`starFits()`) and the demo have a copy each, tested with the tables of `test_patterns`.
- **Profiles** (`lib/core/family`, ARCHITECTURE.md §5.11): a limit never opens a name that is blocked for
  everyone, and `/profiles.txt` that can't be read means "limits may be missing", never "no limits".
  Service names are checked by hand: change `kServicesChecked` with them, and the ids and names in
  `installer/demo/api.js` (a tools test compares).
- **Workflows and Pages deploys:** rules in the skill `security-checklist` §8; zizmor (auditor) +
  actionlint must be clean (CI and pre-commit).
- **Names:** no test globals called `clock`/`time` (libc clash on macOS), nor any identifier `unix`
  (a predefined macro on host compilers).
- **New files:** `tools/format.sh` only formats files git tracks: `git add` new ones
  first, or the pre-commit format check fails on them.

## Skills (.claude/skills/)

`build-flash`, `board-test`, `native-tests`, `dns-protocol`, `upstream-resolvers`, `blocklist`,
`debugging`, `release` (only when the user starts it), `security-checklist`, `web-ui` (design
system for the dashboard, setup portal and installer pages).
