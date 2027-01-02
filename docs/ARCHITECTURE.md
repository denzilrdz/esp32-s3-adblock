# Architecture

This document describes the design of **esp32-s3-adblock**, a Pi-hole-style DNS
sinkhole for the ESP32-S3 (WROOM-1-N16R8: 16 MB flash, 8 MB octal PSRAM). It is a
fork of [M-Abozaid/esp32-c3-adblock](https://github.com/M-Abozaid/esp32-c3-adblock)
(MIT). Read it before changing anything in `lib/core/` or `src/tasks/`.

Status: **implemented and running on an ESP32-S3-DevKitC-1 (N16R8).** Items
marked _(verify on hardware)_ are confirmed against the toolchain and SDK sources but
not yet measured on the board.

---

## 1. Goals and non-goals

**Goals**

1. Block ads/trackers for the whole LAN by answering blocked names locally.
2. Hide DNS query names from the ISP by sending all upstream traffic over
   DNS-over-TLS (DoT), with DNS-over-HTTPS (DoH) as a fallback.
3. Never break the internet: a dead upstream, a bad blocklist, or a reboot must
   degrade gracefully, not stop name resolution.
4. Keep the blocklist current without user action (daily at 02:00 local time).
5. Keep core logic testable on a Mac without hardware.

**Non-goals**

- Full recursive resolution / local DNSSEC validation (see §11).
- Blocking ads served from the same domain as content (e.g. YouTube video ads).
- DHCP server (possible later; not in this release).
- TLS on the dashboard (no realistic budget; see §9).

---

## 2. What we keep, fix, and borrow

### From upstream (esp32-c3-adblock) — keep

- Truncated FNV-1a hashes of domains instead of strings (compact, no per-entry
  allocation, deterministic).
- Parent-domain matching: a listed `ads.example.com` also blocks `x.ads.example.com`.
- Captive-portal Wi-Fi provisioning, Wi-Fi and password reset by holding BOOT (10 s, while running), mDNS name.
- Dashboard CSRF guard (custom header) and HTML escaping. Upstream's Basic Auth is
  replaced by a login form and session cookie (§9), still accepted for scripts.
- Upstream reply matching from issue #10 (random txid, match txid + question +
  source, restore client txid).
- The CI blocklist build (`tools/build_blocklist.py`), extended and run daily.

### Upstream weak points we fix

| #   | Weak point (upstream `src/main.cpp`)                                                                                                                                  | Fix here                                                                                      |
| --- | --------------------------------------------------------------------------------------------------------------------------------------------------------------------- | --------------------------------------------------------------------------------------------- |
| W1  | `forwardUpstream()` blocks the single `loop()` for up to 1 s per query; one slow answer stalls every client, the dashboard and OTA (#40).                             | Separate DNS I/O and upstream tasks with a queue; pipelined DoT with an in-flight table (§4). |
| W2  | `beginBlocklistSwap()` deletes the live list **before** the new one is downloaded/validated; a failed update leaves no blocking (#21).                                | Download to a temp file, validate, then atomic swap; old list stays live on any failure (§6). |
| W3  | Blocklist validation is `size % 5 == 0` only (#20).                                                                                                                   | Versioned header, CRC-32, count/size and sortedness checks (§6.2).                            |
| W4  | Remote fetch uses `setInsecure()`.                                                                                                                                    | Certificate verification with the ESP-IDF CA bundle.                                          |
| W5  | Remote fetch runs inside `loop()`, freezing DNS for the whole download.                                                                                               | Runs in the low-priority maintenance task.                                                    |
| W6  | `MAX_RANGE = 256` clamp in `inFlash()` silently produces **false negatives** once buckets exceed 256 entries (≈1M+ hashes). Harmless on 4 MB, a real bug at S3 scale. | New bucketed index with exact bucket bounds (§6.1).                                           |
| W7  | No response cache; every allowed query goes upstream.                                                                                                                 | TTL-respecting LRU cache in PSRAM (§5).                                                       |
| W8  | Upstream timeout → client gets **no reply**.                                                                                                                          | SERVFAIL after the deadline so clients retry promptly.                                        |
| W9  | No query validation (QR/opcode/QDCOUNT/class); EDNS dropped from blocked replies; non-A types get an empty answer; no TCP.                                            | Full validation, EDNS0, AAAA → `::`, NODATA+SOA for other types, TC + TCP/53 (§5).            |
| W10 | Plain UDP to hard-coded 9.9.9.9:53.                                                                                                                                   | Configurable DoT/DoH/UDP chain with health tracking (§4).                                     |
| W11 | Firmware OTA has no signature check.                                                                                                                                  | App rollback, and updates from the dashboard must be signed by the project (§9).              |

### Borrowed as _ideas only_ from s60sc/ESP32_AdBlocker (AGPL-3.0 — no code copied)

- Daily update at a fixed local time driven by NTP.
- Persist the last good list in flash so boot does not need the network.
- Keep the old list when an update fails (their issue #20: a failed update took the
  whole network's DNS down).
- A "check this domain" tool on the dashboard.
- Local handling of `localhost` / private reverse zones instead of leaking them.

What we deliberately do **not** take from it: exact-match-only lookups, O(n²)
sorted inserts, answers rebuilt with a fixed 60 s TTL, single-threaded forwarding,
and forced weekly reboots.

---

## 3. Module breakdown

The code is split into a **portable core** (no Arduino or ESP-IDF headers; builds
and runs under `pio test -e native`) and a thin **platform layer** that implements
the core's interfaces on the ESP32.

```
lib/core/                     portable C++17, unit-tested natively (pio test -e native)
  dns/        message.{h,cpp}     parse/validate queries, build replies, EDNS0,
                                  truncation, blocked/NODATA/SERVFAIL synthesis
              name.{h,cpp}        wire-name parsing/compare, bounds-checked
              local_zones.{h,cpp} localhost, private zones, canary domains, resolver.arpa
              rewrite_reply.{h,cpp} replies for DNS rewrites (local A/AAAA, CNAME
                                  chain + decompressed upstream records)
              mdns_nsec.{h,cpp}   "no IPv6 address" for our own mDNS replies (§14)
              answer_check.{h,cpp} answers that lead to a blocked name or into the home (§5.13)
              query_policy.h      IQueryPolicy: forward / block / ban / rewrite;
                                  decidePolicy() = policy order, planQuery() = the
                                  whole order with the local and private names
  blocklist/  hash.h              FNV-1a 64 -> 48-bit domain hash
              format.{h,cpp}      v2 header, streaming + full-file validation, CRC
              index.{h,cpp}       MemoryIndex, FileIndex, IndexHolder (lock-free swap)
              matcher.{h,cpp}     custom allow/block sets + parent-domain matching
              pattern_set.{h,cpp} rules with *: linear matching (§6.1)
  rules/      rewrites.{h,cpp}    DNS rewrites: input validation, exact/wildcard
                                  matching, alias chains, loop checks, /rewrites.txt
              rewrite_store.{h,cpp} the table with its file: saves, damaged file
              rule_domain.{h,cpp} normal form of custom block/allow rule domains
              rule_list.{h,cpp}   a rule list as one block of text (§11), edits, file reader
              rule_store.{h,cpp}  both lists and the timed rules: files, what lookups use,
                                  starts without them
              rules_json.{h,cpp}  both lists as JSON while it is sent
              timed_allow.{h,cpp} allow rules that end by themselves (§6.1)
  cache/      response_cache.{h,cpp}  fixed-pool LRU + TTL, slab payloads
  upstream/   transport.h         ITransport (strategy interface)
              framing.{h,cpp}     DoT 2-byte length framing, DoH HTTP/1.1 codec
              health.{h,cpp}      per-upstream health state machine
              forwarder.{h,cpp}   ordered fallback chain, in-flight table, hedging
  sched/      daily_scheduler.{h,cpp}  02:00 local trigger, retry, dedupe
              reboot_schedule.{h,cpp}  optional daily/weekly reboot (§8.2)
  update/     updater.{h,cpp}     download -> validate -> swap, boot recovery
              list_source.{h,cpp} list from the URL or uploaded, order of requests (§6.3)
              firmware_file.{h,cpp} is an uploaded file an update for this board?
              signature.{h,cpp}   is it signed by the project? (§9, Signed updates)
              list_origin.{h,cpp} which URL the loaded list was downloaded from (§6.3)
  config/     config.{h,cpp}      settings, validation, NVS, upstream chain builder
              backup.{h,cpp}      settings file export/import and validation (§8.1)
  follow/     key, wire, exchange, source, follower, copy, service: a second blocker copies
                                  this one's rules and settings (§8.7)
  auth/       auth.{h,cpp}        password hashing, setup code, lockout, Host/Origin,
                                  login sessions
              random_key.{h,cpp}  keys for other programs: read-only key, pause key (§9)
  diag/       hung_start.h        one restart without the custom rules (§4.3)
              restart.{h,cpp}     restart cause names, crash-record summary and
                                  backtrace text (filled by platform/restart_info)
              query_log.{h,cpp}   the query log's ring and privacy levels (§4.4)
              query_log_api.{h,cpp}  GET /api/log: parameters, filters, JSON
              why.{h,cpp}         GET /api/why: what decides about a name (§5.8)
              dns_check.{h,cpp}   "Is it working?": one-time names, who asked for them (§5.10)
              history.{h,cpp}     counters behind the charts: hours, today's lists (§4.5)
              history_file.{h,cpp}  the totals of hours and days on flash
              history_api.h       GET /api/history: the JSON
              top_names.{h,cpp}   the names seen most often in fixed memory
              metrics.{h,cpp}     GET /metrics and GET /api/summary (§4.6)
  clients/    device_list.{h,cpp} names, types and bans by MAC or address, and their files
              device_text.{h,cpp} the text forms of names, types, MACs, addresses
              client_directory.*  the devices seen since boot; who has which address now
              device_store.*      the three together, for the DNS tasks and the dashboard (§5.9)
              discovery.{h,cpp}   names and types from DHCP requests and mDNS answers (§5.9)
              found_devices.*     the table of them and its file; device_finder.* when to
                                  listen, ask and save; packet_queue.h packets from lwIP
              pause_timer.h       pause blocking for N s or until resumed (64-bit ms)
              pause_api.{h,cpp}   what the pause key can ask for and sees (§9)
  help/       help_desk.{h,cpp}   pauses and requests of the help page; help_page.* its rules,
                                  words and JSON; help_service.* the two together with devices,
                                  profiles and rules; list_pause.h for the DNS path (§5.12)
  family/     profiles.{h,cpp}    profiles of some devices: rules, order, /profiles.txt (§5.11)
              profile_store.{h,cpp}  the table with its file; starts and ends bedtimes
              profile_json.{h,cpp}  one form for the API and the settings file
              schedule.{h,cpp}    bedtimes in local time
              services.{h,cpp}    the names of YouTube, TikTok, ...
              safe_search.{h,cpp} official safe-search addresses
  portal/     flow.{h,cpp}        the Wi-Fi setup pages' forms: checks, token, what comes next
              pages.cpp           the pages themselves (§9.1; design rules: skill web-ui)
              saved_wifi.{h,cpp}  the saved Wi-Fi details: reading, saving, forgetting
              reset.{h,cpp}       the reset with the BOOT button (§8.4)
              html.{h,cpp}        HTML in pieces, escaping of network names
              search_gate.h       when "Search again" may use the radio
  hal/        clock.h, random.h, kv_store.h, file_system.h, http_client.h,
              lock.h, logger.h, aead.h, link.h, lan_listener.h  hardware-abstraction interfaces
  util/       crc32, sha256 (+HMAC, PBKDF2), civil_time (+weekday, HH:MM), bytes,
              json (settings-file reader/writer), write_pacer (rests between flash writes),
              fixed_writer.h (text into a fixed buffer),
              block.h (one growing block in memory the owner chooses; never aborts),
              safe_file (rules, bans, rewrites on flash, §8)

src/                          ESP32 only (Arduino core 3.3.12 / ESP-IDF 5.5)
  main.cpp                    composition root: builds objects, injects
                              dependencies, starts tasks
  platform/   esp_clock.h, esp_random.h, serial_logger.h, rtos.h (Mutex),
              psram.h, littlefs_fs.h, nvs_kv_store.h, esp_http.* (HTTPS client),
              mdns_nsec.* (the wrap around the mDNS component, §14),
              hung_start.* (a start that hangs before Wi-Fi, §4.3),
              boot_button.h, status_light.* (§8.6),
              signature_check.* (public keys and ECDSA, §9),
              tls_stream.* (mbedTLS + lwIP), transports.* (DoT, DoH, UDP)
              aes_gcm.h, lan_link.* (following another blocker, §8.7),
              lan_listener.* (DHCP and mDNS for the names of devices, §5.9)
  tasks/      dns_service.*       dns_io, dns_tcp and dns_up tasks
  app/        blocklist_manager.* list install/update, rules, status
              rewrites.h          rules::RewriteStore in PSRAM with its locks (§5.7)
              clients.h           clients::DeviceStore in PSRAM with its locks (§5.9), PauseTimer
              history.*           diag::History in PSRAM and its file (§4.5)
              app_policy.h        the DNS policy used by the tasks, and its read-only
                                  twin for GET /api/why
  web/        dashboard.*         REST API + security checks
              dashboard_log.cpp   the query log's two routes
              dashboard_why.cpp   GET /api/why
              dashboard_check.cpp POST /api/check/start, GET /api/check
              dashboard_history.cpp  GET /api/history
              dashboard_metrics.cpp  GET /metrics, GET /api/summary
              dashboard_keys.cpp  the read-only key and the pause key, /api/pause (§9)
              dashboard_follow.cpp  /api/follow and what is copied (§8.7)
              page/               dashboard page, its script and font (design rules: skill
                                  web-ui); the build joins and gzips them
                                  (tools/embed_page.py), see §9 "Dashboard page"
              portal.*            Wi-Fi join at boot, setup access point, routes of the pages
                                  in lib/core/portal, "Search again"

test/                         Unity tests, one folder per area (test_dns, ...)
  fakes/                      FakeClock, FakeRandom, FakeTransport, FakeHttpClient,
                              MemFileSystem, MemKvStore, packet/list builders
tools/                        build_blocklist.py, site_lists.py (+ tests), make_factory.sh,
                              setup-dev.sh, format.sh, lint.sh, coverage.sh
  sim_board/                  a second blocker as a program for the computer (§8.7)
installer/                    browser installer page (deployed by release CI)
```

`lib/core` must never include `Arduino.h`, FreeRTOS, lwIP or ESP-IDF headers. CI
enforces this by building it in the `native` environment.

---

## 4. Data flow and tasks

### 4.1 Query path

```mermaid
flowchart LR
    C[LAN client] -- UDP/53 --> IO
    C -- TCP/53 --> T53[dns_tcp]
    subgraph core1 [Core 1]
      IO[dns_io<br/>prio 10] -->|validate + parse| P{policy}
      P -- banned / blocked --> SYN[synthesize reply<br/>0.0.0.0 / :: / NODATA]
      P -- local name --> LOC[local answer<br/>localhost, PTR, canary]
      P -- allowed --> CA{cache hit?}
      CA -- yes --> AC{answer check}
      AC -- fine --> RW[rewrite id + TTLs<br/>EDNS, truncate]
      AC -- refused --> SYN
      CA -- no --> Q[(upstream queue<br/>fixed slots)]
      Q --> UP[dns_up<br/>prio 8]
      UP --> CH[fallback chain]
      CH --> DOT1[DoT 1.1.1.1:853]
      CH --> DOT2[DoT 9.9.9.9:853]
      CH --> DOH[DoH 1.1.1.1:443]
      CH --> UDP[plain UDP<br/>optional]
      UP -->|answer| CW[cache insert]
      UP -->|answer check| RQ[(reply queue)] --> IO
    end
    SYN --> IO
    LOC --> IO
    RW --> IO
    IO -- reply --> C
    T53 --> P
```

1. `dns_io` owns the UDP/53 socket. It waits in `select()` on that socket and
   on a loopback "wake" socket (self-pipe pattern), so it sleeps until there is
   work and never polls.
2. Each datagram is validated (§5.1). Invalid → FORMERR/NOTIMP/drop.
3. The **policy** decides: banned client, profile of the device (§5.11), DNS rewrite (§5.7), blocking paused,
   allowlist, custom blocklist, main blocklist. Local names (§5.5) are answered
   just before it, private-use names (`.lan`, …) just after it. The whole order is
   `dns::planQuery()`.
4. Blocked/local replies are built in place and sent immediately.
5. Allowed names are looked up in the **response cache**. Hits are served
   immediately with the client's id, decremented TTLs and fresh EDNS, unless the **answer check**
   (§5.13) refuses the answer to this client. It looks at an upstream's answer too, in step 7, after the
   cache has got it. During an outage a miss can get an old answer (§7.4).
6. Misses are copied into a fixed slot of the **query pool** and the slot index is
   posted to the **upstream queue**. `dns_io` returns to `select()` at once.
7. `dns_up` drains the queue, sends queries through the active transport
   (pipelined on DoT), matches replies via the **in-flight table**, inserts into the
   cache and posts the finished reply slot to the **reply queue**, then writes one
   byte to the wake socket.
8. `dns_io` sends the reply from the UDP/53 socket (the only task that touches
   it). One task per socket is our ownership rule, not an lwIP limit: the prebuilt
   `lwipopts.h` has `LWIP_NETCONN_FULLDUPLEX 1` and ESP-IDF sockets are thread-safe,
   but a single owner keeps socket lifetimes and closes simple.

Why a hand-off at all: a UDP socket buffers only a few datagrams (6 in the prebuilt lwIP,
`CONFIG_LWIP_UDP_RECVMBOX_SIZE`; 16 on the DNS port, below). Anything that blocks the
receiver (a TLS handshake, a 300 ms upstream RTT) drops bursts. The receiver must only
ever do microsecond work.

**The receive queue of the DNS port** holds 16 datagrams (`platform::growUdpMailbox()`).
With 6, 19 of 150 bursts of 7 lookups lost one on the board, although `dns_io` was idle,
and none of the 19 reached it. The likely reason, from the lwIP sources: `select()`
needs lwIP's core lock before it returns, and the `tcpip` task (priority 18, core 0)
takes it again for each packet that is already waiting. So a burst that arrives together
can fill the queue before `dns_io` reads the first datagram. Neither its priority nor
its core changes that.

- lwIP has no option for the size, so the function swaps the mailbox in lwIP's private
  `netconn`, between `socket()` and `bind()`: an unbound socket can't receive. It frees
  the old one, and `close()` frees whichever is in place, also when a failed start is
  tried again. After a start the socket stays open until the next restart, whatever the
  Wi-Fi does.
- If anything isn't as expected, the socket keeps its 6 and the log says so.
- A new ESP-IDF version stops the build until the list in `udp_mailbox.cpp` has been
  checked.
- 16, not more: a waiting datagram keeps one of the 32 dynamic Wi-Fi receive buffers,
  which the upstream connections need too. A flood can still push out the lookups of
  others.

### 4.2 Task layout

| Task                             | Core | Prio     | Stack | Watchdog       | Role                                                                                                                                        |
| -------------------------------- | ---- | -------- | ----- | -------------- | ------------------------------------------------------------------------------------------------------------------------------------------- |
| lwIP `tcpip` / Wi-Fi (IDF)       | 0    | 18 / 23  | IDF   | —              | network stack                                                                                                                               |
| `dns_io`                         | 1    | 10       | 6 KB  | yes            | UDP/53 receive, policy, cache, replies                                                                                                      |
| `dns_up`                         | 1    | 8        | 12 KB | yes            | transports, chain, health, cache insert                                                                                                     |
| `dns_tcp`                        | 0    | 5        | 6 KB  | yes            | TCP/53, ≤ 2 connections, 10 s idle (PSRAM boards only)                                                                                      |
| `web`                            | 0    | 0 (idle) | 10 KB | no (heartbeat) | dashboard, REST API, ArduinoOTA (see §4.3)                                                                                                  |
| `wifi_supervisor`                | 1    | 2        | 4 KB  | yes            | Wi-Fi recovery, resolver re-pointing, software watchdog checker supervision, start and end of timed allow rules (§6.1), status light (§8.6) |
| maintenance (Arduino `loopTask`) | 1    | 1        | 16 KB | yes            | DNS startup retry, scheduler, blocklist update (HTTPS), MAC lookups, OTA health mark, BOOT button, asking the main blocker (§8.7)           |

The DNS tasks are named `dns_io`, `dns_up` and `dns_tcp` in code (`src/tasks/dns_service.*`).
They wait for a startup notification until their shared queues, memory and sockets
are all ready. Failed starts release those resources and retry every 10 s; the web
dashboard stays available. TCP is attempted twice before UDP-only is allowed.
Blocklist downloads wait for both working DNS and the independent Wi-Fi supervisor.
MAC addresses are read from the ARP table inside lwIP's own thread. The DNS tasks ask for that
with a message allocated at boot, post it without waiting and spin for the answer, at most
200 µs (`platform::ArpTable`, §5.9).

- DNS work is pinned to **core 1**, away from Wi-Fi/lwIP on core 0, and runs above
  everything we own. It stays well below `tcpip` (18) so it can never starve the
  network stack.
- The updater does long blocking HTTP and flash writes, so it lives in the
  lowest-priority task.
- **Flash writes stall both cores** (the cache is disabled during SPI-flash erase
  and program), and PSRAM is reached through the same cache. DNS therefore pauses
  for tens of milliseconds per 4 KB block of a blocklist, less for an NVS write.
- **Long writes rest in between** (`util::WritePacer`). Short stalls add up: a 3.8 MB
  upload over a fast link used to be ~40 s of erases back to back, and once a TLS
  handshake (`dns_up`) took what was left of core 1, so the Wi-Fi supervisor starved and
  the task watchdog restarted the board (2026-12). Before each write the writing task now
  sleeps for as long as the previous one took, minus the time that has passed since
  (waiting for the network), so one writer leaves the CPUs at least half of the
  time. The sleep comes in steps of ≤ 50 ms with the watchdogs fed after each, and is at
  most 1 s per write. This covers blocklist uploads and downloads, the dashboard's
  firmware upload (which erases 64 KB at a time) and `util::SafeFile` (§8: an import of 2 ×
  1000 long rules writes ~125 blocks; it also sleeps 3 ms per 16 KB read back). An edit that
  writes one block rests once, ~40 ms. ArduinoOTA hides its writes: it sleeps a
  fixed 5 ms after each ~1.4 KB. A flash-bound transfer takes up to twice as long, one
  that waits for the network no longer than before. Deleting or renaming a file only
  updates LittleFS metadata: its blocks are erased when they are next written.
- **Checking and loading a list** comes after the last write: `validateFile()` reads it
  twice and `install()` once, ~11 MB for the largest. Reads don't erase, but each one stops
  both cores briefly too; without a pause they starved `dns_tcp` and lwIP on core 0 until the
  task watchdog restarted the board. There is no fixed share here: the progress callback
  sleeps 3 ms every 16 KB (`blocklist::kProgressBytes`; one tick at boot, where `setup()`
  waits), about 2 s in all for the largest list. The log says how long it
  took (`checking and loading took … ms`, sleeps included).
- **Locks held for long work are not mutexes.** FreeRTOS gives a task its own priority back
  only when it holds no mutex at all. The update lock is held for a whole upload or update,
  so as a mutex it kept a priority inherited for a moment (the Wi-Fi task waiting for the
  flash) until the end: the web task ran at priority 23. It is a `platform::LongLock`, a
  binary semaphore without inheritance; `platform::Mutex` is for short locks. So are the
  locks held while rules, bans or rewrites are saved (a full rule list takes seconds).
  Without inheritance a waiter can wait long, so watched and DNS tasks only try a
  `LongLock`: the owner's changes are made by the web task alone, and the maintenance task
  leaves the rewrites, the timed allow rules and new addresses of devices to its next tick if the web task is saving.

### 4.3 Watchdog

The IDF already starts the task watchdog (TWDT) with `CONFIG_ESP_TASK_WDT_TIMEOUT_S = 5`,
panic on, watching IDLE0. We do **not** call `esp_task_wdt_init()` again. Each of
our tasks calls `esp_task_wdt_add(NULL)` and `esp_task_wdt_reset()` once per loop
iteration (`esp_task_wdt_add(NULL)` keeps the same signature in IDF 5). Every blocking call in a
watched task has a timeout below 5 s; the updater resets the watchdog after each
downloaded chunk, and long blocklist validations feed it through a progress callback.
What counts is how long busier tasks may keep a task from running: `wifi_supervisor` works
every 2 s but feeds every 500 ms, which leaves it 4.5 s. The maintenance loop feeds every
50 ms or so; its longest step without feeding is the 2 s wait of the dashboard self-check
after a firmware update.
The 5 s timeout is kept as is. Shared code (TLS, HTTP, the blocklist load during
`setup()`) feeds it through `platform::feedWatchdog()`, which skips tasks that are not
subscribed: ESP-IDF 5 logs an error for those.

Exceptions, both found on hardware (2026-10-23):

- **`web` is not on the watchdog and runs at idle priority.** Arduino's WebServer
  busy-waits with `yield()` while a request trickles in and retries a blocked send for
  ~10 s; at priority 3 that starved IDLE0, so one phone's Wi-Fi hiccup mid-request
  reset the board (`tools/http_stall.py` reproduces it). Those waits are bounded by the
  library (`WEBSERVER_MAX_LINE_WAIT` 2 s, `WEBSERVER_MAX_HEADER_WAIT` 4 s in
  `platformio.ini`), and the page (gzipped) is sent in pieces under a 20 s deadline
  (`util::sendWithDeadline`): each byte sent resets NetworkClient's retry count, so a
  client reading a trickle at a time could otherwise hold the task for hours.
- **The blocklist download pauses the watchdog** (`platform::WatchdogPause` in
  `EspHttpClient::get`): `esp_http_client_open()` does DNS + TCP + TLS per redirect hop
  with no way to feed in between. A 5 min overall deadline bounds it instead.
- **TLS handshakes** feed it from the BIO callbacks (each socket call ≤ 1 s), since one
  `mbedtls_ssl_handshake()` call runs the whole handshake; the handshake deadline is
  enforced there too.

**A start that hangs before Wi-Fi runs** (`diag/hung_start.h`, `platform/hung_start.*`): the
software watchdog doesn't run yet, `setup()` isn't watched, and the BOOT button is only
polled once the join loop runs. Before `setup()` loads the user's lists it sets a mark in RTC
memory and starts a 2 min timer; both are cleared when the radio runs. If the timer fires, or
the board crashes in between, the next start finds the mark and leaves the custom rules on
flash. It says so after either cause: the rule cards show that the rules are switched off but
still stored, with a button that loads them, `/api/stats` has `rulesState.skipped`,
`/api/health` the issue `rules_off`, and the log an error. The button (`POST /api/rules/load`),
the first edit, import or export, and a power cycle bring them back, always **both lists and the
timed allow rules (§6.1), or nothing** (`rules::RuleStore`): an allow rule is often the
exception to a block rule. Without the memory for all of them they stay off (507). If one file turns out to be damaged, what could be
read of it applies next to the other list, as at a normal start, and the card and
`rules_incomplete` say so. The board restarts itself only once: a second start
that hangs has another cause, and restarting would not help. A power cycle or the reset
button always starts normally. While an update is unconfirmed the timer stays off, since the
rollback guard (§9) decides then. The restart skips ESP-IDF's shutdown handlers:
`esp_wifi_stop()` is one and could wait for the call that hangs.

**Software watchdog** (`diag::LivenessMonitor`, wired in `src/main.cpp`): everything
the hardware watchdog can't see has a backstop, so a real hang always ends in a
restart whose reason names it (_Settings → Technical details_):

| Activity             | Beats                             | Limit  | Why the hardware watchdog misses it           |
| -------------------- | --------------------------------- | ------ | --------------------------------------------- |
| `web task`           | each loop, each upload chunk      | 10 min | not subscribed (above)                        |
| `blocklist download` | armed for the whole `get()`       | 6 min  | paused; also a server trickling bytes forever |
| `upstream task`      | each `dns_up` loop                | 30 s   | fed inside TLS I/O: an I/O livelock stays fed |
| the checker itself   | `check()` every 5 s (`esp_timer`) | 30 s   | checked by the Wi-Fi supervisor (watched)     |

Each limit sits above the slowest legitimate case (bounded slow clients: seconds;
download: 5 min deadline; one `dns_up` loop: ≤ 4 s `maxBlockingMs`), so slowness never
restarts the board; `test_netsim` checks the download limits against 90 days of bad
internet. Activities are armed only once their task runs (boot may wait minutes for
Wi-Fi). The check runs in the `esp_timer` task and prints with `esp_rom_printf`, not
the logger, whose mutex a stuck task might hold. `dns_io`/`dns_tcp`, the Wi-Fi supervisor,
the maintenance task and IDLE0 stay on the hardware watchdog alone: they feed it only at the top of
their loops. `tools/selftest_board.py` with the `esp32s3_selftest` build hangs each
activity on the board and checks the restart reason. While a new image is on trial a silent `web task`
restarts nothing (§9, Rollback); its 10 minutes start when the image is kept. The others count as always.

### 4.4 Query log

`diag::QueryLog` keeps the newest queries in one 256 KB PSRAM buffer, allocated at boot:
a byte ring of variable-length records (22 bytes + the name: sequence number, time since
boot, client IPv4, type, outcome, rcode, duration, name), so about 4,800 typical ones fit.
The oldest are dropped whole. Without the buffer DNS runs as usual and the API says
`"available": false`.

**One record per client query**, written by `DnsService::logged()` with the reply it gets:

| Outcome     | When                                                                                                                                                                                                                                               |
| ----------- | -------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------- |
| `blocked`   | a rule or the list (`PolicyAction::kBlock`), or the answer check refused the answer (§5.13)                                                                                                                                                        |
| `banned`    | the client is banned                                                                                                                                                                                                                               |
| `rewritten` | a DNS rewrite, under the client's name; an alias looked up upstream is recorded when that answer is ready, with the rcode the client got (SERVFAIL for an upstream error)                                                                          |
| `local`     | a name the device answers itself, private-use names included (§5.5)                                                                                                                                                                                |
| `cached`    | a cache hit, or an old answer (`by` `stale`, §7.4)                                                                                                                                                                                                 |
| `forwarded` | an upstream answered, whatever its rcode; recorded by `dns_up` when the answer is ready, with the whole duration                                                                                                                                   |
| `failed`    | nobody answered (upstream timeout) or the device itself refused or gave up: client over its share, pool full, answer over 4 KB, rewrite loop or bad target, type ANY (NOTIMP), a class other than IN (REFUSED), EDNS version above 0 (BADVERS, 16) |

`"by"` says more about some: `profile` or `closed` (§5.11), `cname`, `rebind` or `no_address` (§5.13), and `stale` for an old answer as no upstream answered (§7.4). If the answer
decided, `"leadsTo"` has the name or address that it leads to. Only these records are longer for it, by
that text and 3 bytes. The filter `q` looks for it too.

Not recorded: the device's own lookups (127.0.0.0/8), malformed packets, opcodes
other than QUERY, and sources outside the LAN.

- **Lock:** `dns_io`, `dns_tcp` and `dns_up` write, the web task reads. One mutex (with
  priority inheritance) is held for a single record's copy, or 1 KB of an erase. It is a
  leaf: it is taken with no other lock held, and nothing is locked, logged, allocated or
  formatted inside it. A reader copies one record per lock, newest first, and stops when
  the writers have dropped the rest.
- **Privacy level** (setting `qlog`: `full`, `anon` without the client address, `off`):
  applied when writing, under the same lock as the erase that a stricter level brings. So
  a query in flight during the switch is recorded at the new level or not at all.
  Erasing also overwrites the buffer; at boot it is overwritten too, because PSRAM keeps
  its contents over a software restart.
- **`GET /api/log`** walks the ring at most once per request (≤ ~11,900 records), feeds
  the web task's software watchdog every 64 records and returns at most 100, so the
  answer stays under 66 KB. `since` ends the walk early: polling is cheap. Sequence
  numbers are 32-bit and compared by distance. `reset` changes when the log is erased or
  the board restarts: a page then drops what it holds and asks again without `since`.

### 4.5 Counters behind the charts

`diag::History` counts the same queries as the log, right after it in `DnsService::logged()`:

- **Hours:** one entry per local clock hour, for 8 days (192 shown, 208 kept): all lookups,
  the blocked, cached and forwarded ones, and the summed answer time of each of the three. The
  rest of the seven outcomes (local, rewritten, banned, failed) is only in the first number.
  A banned client's lookups are not "blocked" here, unlike in `/api/stats`. The time is
  measured until the reply is built, before it is sent. Counts are 32-bit (8 days at 1,000 a
  second are 0.7 billion), the sums 64-bit microseconds.
- **Days:** lookups and blocked ones of each finished local day, 30 shown and 40 kept, 16 bytes each. They are not
  counted but added up from the hours, in `tick()`: when a day has ended, when the clock is first
  known, and when today's midnight is another moment than before. So the DNS tasks have no extra work, a day that
  ended while the board was off is there too, and an update from 1.0.0 starts with the days its hours
  reach. Each day also says how many of its clock hours are known; fewer than it had (23 to 25) means only partly
  known. An hour counts as known if the board was on at any time in it, so a gap of up to almost 2 hours isn't noticed
  (off from 08:07 to 09:57; or an hour of counts lost in a power cut, and then off for 55 min). `/history.bin`
  has no room for more. Nothing is removed by age: a board that is rarely on keeps its last 40 days, however old.
- **Today**, since local midnight: lookups and blocked ones per device, and the most blocked
  names. 96 devices are counted, the 32 busiest shown; if more addresses than that turn up in a
  day, a new one replaces the quietest.
- **Most blocked names** (`diag::TopNames`): 256 names, the first 64 of them ranked by count. Up
  to 256 different blocked names a day every count is exact. After that a new name replaces the
  less frequent of two picked at random below the first 64 and counts from 1, so a count is
  never too high; it is too low by what came before the name got its place for the last time.
  (With one pick a name that becomes popular late on a busy day was often missing.) The usual
  method (Space-Saving: a new name goes on from the smallest count) was replaced because a flood
  of made-up names filled the list with false counts. "Who asked most" still uses it, with 4
  places per name, so it can be wrong when many devices ask for one name. Names that share a
  hash chain (at most 8 are kept, the hash is seeded at boot) can't make a lookup slow.

  Under a flood of made-up names, simulated with 5,000 ordinary blocked lookups a day, 300 runs
  each; "shown" is the lowest part of its true count that one of the five most blocked names had,
  on average (0% if it was missing):

  | Made-up lookups a day      | Of the ten names shown, made up | The real first five                               |
  | -------------------------- | ------------------------------- | ------------------------------------------------- |
  | 100,000, each name once    | 0                               | all there, shown 97%                              |
  | 850,000, each name once    | 0                               | nearly always all there (0.3% missing), shown 76% |
  | 300,000, each name twice   | 1.3                             | 2% missing, shown 53%                             |
  | 300,000, each name 3 times | 5                               | 19% missing, shown 9%                             |
  | 850,000, each name 3 times | 8                               | 61% missing: the list says little                 |

  The made-up names shown there are real counts too: they were asked for that often.

**Hot path.** Counting could not move to a slower task: the log's ring holds 5 s at 1,000
queries a second, and the maintenance task can be busy for minutes. So `record()` does bounded
work under its own leaf lock: two cache lines of the hour, a scan of at most 96 addresses, and
for a blocked name one chain (≤ 8), a binary search (≤ 7 steps) and one swap. It never asks for
the wall clock: `tick()` (maintenance task, every 2 s) works out beforehand when the hour ends
and whether the day ends with it, so an hour changes on time while that task is busy.

Most other holders take the lock for one entry at a time (the hours and devices of the answer,
the file, overwriting erased names). Three do more in one go: `snapshot()` copies the ten names
shown (up to 2.5 KB, usually a few hundred bytes), or one that rises meanwhile would be there
twice, and `restartLists()` clears the lists' indexes (2.2 KB) at midnight, inside a query, or
when they are cleared or the level changes. `addressChanged()`, in a DNS task when a device has
another address (§5.9), looks through up to 96 addresses and the 4 askers of each of the 256 names.
A DNS task waits for that.

Cost of `record()`, measured on the board on 31 Dec 2026 with the CPU's cycle counter (240 MHz,
two windows of 30 s, 6,900 lookups, none lost). From the call to the return: with the uptime,
the hash and the mutex, and with whatever interrupted it. Measuring adds 0.6 µs.

| Lookup                                                  | Average | Maximum |
| ------------------------------------------------------- | ------- | ------- |
| From memory                                             | 26 µs   | 45 µs   |
| Blocked, name already in the table                      | 48 µs   | 88 µs   |
| Blocked, new name (half of them 200 characters or more) | 73 µs   | 144 µs  |

That is little next to an answer time of about 8 ms: the DNS latency was the same with and
without the counters.

**Clock.** Hours are identified by the unix time of their start; that time and midnight come
from the time zone rules, so half-hour zones and days of 23 or 25 hours need no special case.

| Case                      | What happens                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                        |
| ------------------------- | ------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------- |
| Clock not set yet         | Hours are counted by uptime and moved once it is set, each to the clock hour that holds its middle. If that takes over an hour they can be up to half an hour off. Restarting before the clock was set loses them                                                                                                                                                                                                                                                                                                                                                                                                   |
| Clock stepped             | Counting goes on in the hour that is right now, new or existing. Nothing is deleted then, as the new time may be the wrong one: hours a wrong clock made fall outside the last 8 days, which is all that is shown, and later make room. An hour that begins because time passed starts from zero, so what a clock that was ahead counted in it doesn't come back. The price: a clock that is wrongly behind for hours erases the real hours it goes through, one as each of them begins. Exceptions: an hour the clock was put back into by up to 5 min goes on, and so does one that began while the board was off |
| New time zone             | New hours start at the new zone's full hours; old ones keep their start                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                             |
| Lists older than midnight | After a clock step or a new zone, lists that reach back more than 5 min before today's midnight start again. `since` always says from when they count: midnight, the start, or when they were cleared or the level changed                                                                                                                                                                                                                                                                                                                                                                                          |

The finished days, each time they are added up again:

| Case                                 | What happens                                                                                                                                                                                            |
| ------------------------------------ | ------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------- |
| Same midnight as before              | Replaced only by a sum of more known hours, or of as many with more lookups. So hours that made room, were erased by a wrong clock or got lost in a crash never make a day smaller                      |
| Another midnight (a new time zone)   | Replaced if the day lies within the last 8 days and the kept hours reach it: each lookup stays in one day. Older days keep the numbers of their time, so the one at the border can be off by some hours |
| A day begins as time passes          | What is there for its date is erased, as with an hour: a clock that was ahead made it. If the board is off at that midnight, the made-up counts can stay                                                |
| Clock wrongly behind over a midnight | The price: the real days it goes through are replaced. Mostly by days known only in part, but a clock that is behind for several days makes whole ones with wrong numbers                               |
| All 40 places taken                  | The oldest day before the last 30 makes room, then one in the future. The 10 spare places cover a clock that is wrong for 10 days                                                                       |

**Privacy.** The lists follow the query log's level (§4.4), under the same lock as the
counting: `anon` keeps names without devices, `off` keeps neither. Any change of the level
starts them again (also a looser one, or `since` would be wrong for the part that is new), and
`POST /api/log/clear` too; erased names are overwritten. They are in RAM only. The totals of
hours and days are numbers and stay at every level; blocking doesn't depend on any of this.

**File** (`/history.bin`, `util::SafeFile`, §8): only the hours, 16 bytes of header (magic
`ADHT`, version, count, CRC-32) and 38 bytes each, at most 7,920 bytes = 2 flash blocks. The
maintenance task writes it at most once an hour, and only if there were lookups; before a
planned restart (dashboard, schedule, firmware update, BOOT button, static IP trial, 10 min
without Wi-Fi) it is saved once more. After a power cut or a crash up to an hour is missing.
A damaged file, or one of another version, is dropped with a log line and replaced by the next
save. Wear, calculated: a save erases about 2.3 blocks (2 of data, the directory's now and
then), so about 20,000 a year. LittleFS spreads them over the free blocks, 1,000 or more of 2,016,
so about 20 erases per block and year of the 100,000 it is rated for. The daily list update
(~1.9 MB) erases about eight times as much.

The days are in a file of their own (`/days.bin`, magic `ADDT`, the same header, at most 656 bytes), because 1.0.0 drops a
`/history.bin` with anything else in it. That one is unchanged, so going back to 1.0.0 keeps the 8 days; it ignores
the new file. It is written in the same save as the hours and after them, only if a finished day has changed:
about once a day, calculated 700 more erased blocks a year. If it is damaged, the days
are added up again from the hours. If it only could not be read at boot, it is left alone: each save tries to read
it again first, and adds what it holds. After 24 failed tries (a day) it is given up and written anew.

**`GET /api/history`** (login, `no-store`): the page asks once a minute. Snapshot (14 KB) and
answer (reserved at its largest size, 45 KB) are one PSRAM block each for the time of the
request. 503 without memory for the tables.

```json
{
  "now": 1767139200,
  "you": "192.168.1.23",
  "hours": [[1767135600, 250, 50, 110, 80, 9, 31, 1920]],
  "days": [[20452, 24310, 5120, 24, 24]],
  "today": {
    "since": 1767119400,
    "names": true,
    "devicesOn": true,
    "devices": [
      {
        "ip": "192.168.1.23",
        "mac": "aa:bb:cc:dd:ee:ff",
        "n": 2066,
        "b": 412,
        "name": "Dana's phone",
        "type": "phone"
      }
    ],
    "top": [{ "d": "doubleclick.net", "n": 412, "ip": "192.168.1.23", "name": "Dana's phone" }]
  }
}
```

An hour is start, lookups, blocked, cached, forwarded, and the summed milliseconds of these
three; the last one is running. A day is its number (days since 1970-01-01 by the local calendar), lookups,
blocked, known hours and hours it had; today isn't in `days`, and a day without a known hour is missing. `now` is 0, `hours` and `days` are empty until the clock is set. `names`
and `devicesOn` say what the level allows; `mac` is empty until it is known. A
device that gets another address keeps its counts (§5.9).

### 4.6 Totals for other programs (`GET /metrics`, `GET /api/summary`)

`diag::writeMetrics()` writes the text format 0.0.4 of Prometheus, `diag::writeSummaryJson()` a small JSON for
the REST sensors of Home Assistant ([HOME_ASSISTANT.md](HOME_ASSISTANT.md)). Both open with the read-only key
(§9) or a login. They are made of `diag::HealthInput`, the DNS counters and the state of the upstreams, so they
have no devices, names, addresses or settings. The only text from the settings is the label
`upstream`, one of the fixed names of `config::buildChain()`: `custom-dot` for a server of the owner's own.

- **Names stay:** a metric or field is never renamed or given another meaning; a new one may be added.
  `test/test_metrics` compares whole answers.
- **Counters** (`_total`) start at 0 with every start, apart from `adblock_boots_total` and
  `adblock_crashes_total` (NVS). They overlap, so they don't add up. `adblock_issue` has a series for each issue code,
  also at 0, so that an alarm can end.
- **Not known** (no lookups in 5 minutes, no temperature, no clock): no sample, or `null` in the JSON,
  never a 0.
- `today` is `diag::History::today()`: the hours since local midnight, as in `GET /api/history`.
- **Cost of a request:** one buffer in PSRAM, 12 KB or 1.3 KB, freed after the answer; no `String` for the text
  and no lock held while it is written or sent. A usual answer has about 7 KB, the longest possible one fits (tested). It is sent
  by `sendBody()` with its total deadline. The single web task answers one request at a time and at
  idle priority, so a program that asks too often slows down the dashboard, not DNS. There is no other rate limit
  for the right key.

---

## 5. DNS message handling

### 5.1 Validation of client queries

- Shorter than 12 bytes, or QR = 1: drop silently (prevents reflection loops).
- OPCODE ≠ QUERY → NOTIMP. QDCOUNT ≠ 1 → FORMERR.
- Question name: labels ≤ 63, name ≤ 255, no compression pointers in the question,
  stays inside the packet → otherwise FORMERR.
- QCLASS ≠ IN → REFUSED (also covers `version.bind` CHAOS probes).
- At most one OPT RR in the additional section. A malformed OPT → FORMERR. An OPT
  with version > 0 → BADVERS.

### 5.2 Blocked replies

Modelled on Pi-hole's `NULL` mode and AdGuard Home's `null_ip` mode:

| Query type                            | Reply                                                                                                                                     |
| ------------------------------------- | ----------------------------------------------------------------------------------------------------------------------------------------- |
| A                                     | NOERROR, one A record `0.0.0.0`, TTL = `blocked_ttl` (default 10 s)                                                                       |
| AAAA                                  | NOERROR, one AAAA record `::`                                                                                                             |
| HTTPS (65), SVCB (64), any other type | NOERROR with **no answer (NODATA)** plus a synthetic SOA in the authority section, so clients cache the negative answer for `blocked_ttl` |
| ANY                                   | NOTIMP (RFC 8482 permits a minimal reply; no amplification)                                                                               |

All blocked and local replies use RA = 1, AA = 0 and AD = 0, copy RD and the ID,
and echo the question.

**Why not NXDOMAIN?** RFC 8020 lets resolvers treat NXDOMAIN as "nothing exists
below this name", which can poison unrelated subdomains. NODATA is also what
AdGuard Home returns for HTTPS records. Answering HTTPS/SVCB with NODATA matters
because modern browsers query them first, and a real HTTPS record could carry
ECH or `ipv4hint` addresses that bypass the A-record block.

When the query carried an OPT RR, the reply carries one too: payload size 1232, the
client's DO bit echoed, and an **Extended DNS Error** option (RFC 8914) with code
15 "Blocked" (17 "Filtered" for a banned client). Old answers have 3 or 19 (§7.4). Clients that do not understand
EDE ignore it.

### 5.3 EDNS0 (RFC 6891)

OPT is hop-by-hop. We strip it from upstream answers before caching. On every
reply we build our own: advertised UDP size 1232 (DNS Flag Day 2020), the client's
DO bit echoed, and the extended RCODE recomputed. Upstream queries carry our own OPT
(size 1232, plus padding — see §5.6).

### 5.4 Truncation and TCP

- UDP reply limit = the client's OPT size clamped to [512, 1232], or 512 without
  EDNS.
- If an answer exceeds the limit, we send header + question + OPT with **TC = 1**
  and empty sections (RFC 2181 §9, RFC 6891 §7). The client retries over TCP.
- `dns_tcp` serves TCP/53 (RFC 7766 says resolvers MUST support TCP) with 2-byte
  length framing, at most 2 concurrent connections (socket budget, §11) and a 10 s
  idle timeout. It uses the same pipeline, cache and upstream queue as UDP. Abuse
  limits: a frame must arrive within 2 s (slow-loris), at most 4 queries in flight per
  connection and 8 for all of TCP, each `send()` times out after 500 ms and a whole
  reply after 1 s (`util::sendAllWithDeadline`; a client opening its window a few
  bytes at a time used to hold `dns_tcp` past the 5 s watchdog and reboot the board).
- Upstream DoT/DoH answers are never truncated (stream transports), so we always
  hold the full answer to cache.

### 5.5 Local answers (no upstream leak)

- `localhost.` and `*.localhost.` → `127.0.0.1` / `::1`.
- Reverse lookups for RFC 1918/6303 private ranges (`10.in-addr.arpa`,
  `168.192.in-addr.arpa`, ...) and `.local` (mDNS) → NXDOMAIN locally. With the
  setting off (`priv_rev`, on by default) they are forwarded like any other name; there
  is no way to send them to the router instead.
- `lan`, `internal`, `home.arpa` (RFC 8375) and everything below them → NXDOMAIN
  locally, under the same setting. Turn it off if a custom upstream knows these names.
  Checked **after** the policy (`dns::classifyPrivateName()`), so a DNS rewrite for
  `nas.lan` wins (§5.7); an alias pointing at such a name without a rewrite of its own
  gets the CNAME with the local NXDOMAIN. One exception (RFC 8375 §4): a DS query with
  the DO bit for exactly `home.arpa` is forwarded, because the public zone's proof that
  the delegation is insecure lets a validating resolver behind the device accept
  rewrites such as `nas.home.arpa`.
- `resolver.arpa` and everything below it → NODATA, always (RFC 9462 §6.1: discovery of
  the resolver's own encrypted endpoints, which this device doesn't have; forwarding it
  would return the public resolver's).
- `use-application-dns.net` → NXDOMAIN. This is Firefox's canary domain; it tells
  Firefox not to enable its built-in DoH, which would otherwise bypass the
  blocker. On by default.
- `mask.icloud.com` / `mask-h2.icloud.com` → NXDOMAIN (disables iCloud Private
  Relay on the network). **Off by default**, because it changes Apple-device
  behaviour. For a device with a profile it is always off (§5.11).

### 5.6 Optional privacy features (proposed defaults)

| Feature                                         | Default | What it does                                                                                                                                                                                                                                                                                                              |
| ----------------------------------------------- | ------- | ------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------- |
| EDNS padding (RFC 7830 / RFC 8467)              | **on**  | Pads upstream DoT/DoH queries to a multiple of 128 bytes, so query length leaks less about the name. We do not pad replies to LAN clients (plain UDP; no value).                                                                                                                                                          |
| DNSSEC AD-flag pass-through (RFC 6840 §5.7–5.8) | **on**  | Upstream queries set AD = 1. AD from an upstream reached over a verified DoT/DoH session is trusted and passed on, but only to clients that set AD or DO in their query. The dashboard shows the share of validated answers. AD is cleared on plain-UDP fallback (unauthenticated channel), and on blocked/local answers. |
| Strict mode (no plain fallback)                 | off     | See §7.                                                                                                                                                                                                                                                                                                                   |

### 5.7 DNS rewrites (local records)

The dashboard's _Blocking_ page (_Redirects_) answers a name with a fixed address or aliases it to
another name, for good or for 1 minute to 24 hours (the page offers 15 min … 24 h). Modelled on
AdGuard Home's DNS rewrites and Pi-hole's local DNS / CNAME records, plus an expiry.
Code: `lib/core/rules/rewrites.*` (table), `lib/core/dns/rewrite_reply.*` (replies),
`lib/core/rules/rewrite_store.*` (file, tested natively), `src/app/rewrites.h` (locks), `DnsService::processRewrite()`.

- **Matching:** `example.com` matches only that name; `*.example.com` matches every
  name below it but not `example.com` itself. An exact entry hides every wildcard;
  among wildcards the longest wins. Names are case-insensitive.
- **Per name:** one IPv4 and/or one IPv6 entry, or one alias (CNAME), never both (RFC
  1034 §3.6.2). Re-adding the same name and kind replaces the answer and the time,
  so a timed one also replaces a permanent one, for good.
  At most 64 entries (`RewriteTable::kMax`).
- **Order in the pipeline:** local zones (§5.5) → banned client → **rewrite** →
  pause/blocklist → private-use names (`.lan`, `.internal`, `home.arpa`, §5.5). A
  rewrite therefore wins over the allow and block lists and the local NXDOMAIN, and works
  while blocking is paused, but never helps a banned client. The device's own lookups
  (127.0.0.1) are not rewritten, so a rewrite can't break NTP, the blocklist download
  or the update check. Names answered locally anyway (localhost, private reverse
  zones, `.local`, `resolver.arpa`, the canaries, with every optional zone counted as on) are
  refused as rewrite names and as alias targets.
- **Replies** (all: RA = 1, AA = 0, **AD = 0**, ID/RD/CD copied, question echoed, our
  own OPT when the query had one, TC = 1 when it doesn't fit):

  | Rewrite → query                    | Reply                                                                                                    |
  | ---------------------------------- | -------------------------------------------------------------------------------------------------------- |
  | IPv4 → A / IPv6 → AAAA             | the address                                                                                              |
  | address → any other type           | NOERROR, no answer (NODATA) + synthetic SOA: a real AAAA or HTTPS record can't bypass the rewrite        |
  | alias → CNAME query                | the CNAME chain only                                                                                     |
  | alias → target has a rewrite       | the CNAME chain, then the target's address (or NODATA + SOA), all local                                  |
  | alias → target without a rewrite   | the CNAME chain, then the answer and authority records of the target's own lookup (cache, else upstream) |
  | alias → private-use name (§5.5)    | without a rewrite for it: the CNAME chain, then the local NXDOMAIN + SOA                                 |
  | loop, or a chain > 8 names / 512 B | SERVFAIL (add-time checks refuse these; this only guards entries that changed underneath)                |

- **Alias resolution:** the client's query is re-issued for the last name in the chain
  through the normal cache/upstream path, so the target's answer is cached under its
  own name. The pending slot keeps the client's query and the chain; on the answer
  (`onAnswer`) or a failure (`onFailure`) the reply is built for the client's
  question, never the target's. The upstream records are copied with every name
  decompressed (owner names and the RDATA of NS, CNAME, SOA, PTR, MX, SRV, DNAME and
  the other RFC 3597 §4 types), because their compression pointers point into a
  different message; other RDATA is copied byte for byte. Only NOERROR and NXDOMAIN
  answers are wrapped (NXDOMAIN keeps the CNAME, RFC 6604); anything else becomes
  SERVFAIL. The target is not checked against the blocklist: the user asked for it.
- **TTL:** every record (synthetic or copied) is capped at
  min(30 s, time left), so clients drop a rewrite within 30 s of its removal or
  expiry (a permanent one always has the 30 s); a copied TTL above 2³¹−1 counts as 0 (RFC 2181 §8).
- **Permanent rewrites** (`m=0`): an entry whose end is never reached, so lookups treat it like
  any other. It doesn't wait for the clock: it answers right after a start, and is saved
  without a clock too. In `/api/stats` it has `"s":0,"wait":false`; one that waits for the
  clock has `"s":0,"wait":true`. In the file its expiry is `0`. Firmware up to v0.10.0 skips
  such a line: after a rollback the name is not rewritten, and the line is lost with the next
  save there. They are in the settings file (§8.1).
- **Time and persistence:** expiry is kept in monotonic milliseconds, so NTP steps
  never shorten or extend a rewrite. `/rewrites.txt` stores one
  `<domain> <answer> <unix expiry>` line per entry, written with `util::SafeFile` (§8;
  `/rewrites.tmp` left by firmware up to v0.10.0 is still recovered). Entries read at boot
  stay inactive until the clock is synced, then get their remaining time back; those
  already expired, or ending more than 24 h + 60 s in the future (a clock that was
  wrong when they were saved), are dropped. A timed rewrite added before the clock is synced
  is saved once it is (until then its absolute end time is unknown). The file is
  written outside the table's mutex, so lookups never wait for flash; after a failed
  write the dashboard says "not saved yet" and it is retried every minute.
- **Hot path:** `resolve()` is a linear scan of at most 64 entries (skipped without a
  lock when the table is empty), allocation-free; the alias chain is built in a
  per-task `RewriteAnswer` (not on the 6 KB task stacks).

### 5.8 "Why is this blocked?" (`GET /api/why`)

`GET /api/why?name=<name>[&client=<IPv4>]` (login) says what the board does with a name
now, for a device that isn't banned or for `client`. `name` may be typed as a rule is
(case, `*.`, trailing dot), as a single label (`localhost`) or as an `http(s)://` URL, whose
host counts. 400 for anything else, for a name no query can carry and for a client address
that the DNS service wouldn't answer.

```json
{
  "name": "x.ads.example.com",
  "client": "",
  "outcome": "forwarded",
  "by": "allow_until",
  "rule": "example.com",
  "secondsLeft": 3120,
  "next": { "outcome": "blocked", "by": "blocklist", "rule": "ads.example.com" }
}
```

- `outcome` is one of the query log's (§4.4). `forwarded` stands for "from the cache or an
  upstream".
- `by`, in the order in which they are asked:

  | `by`                   | What decides                                                   | `rule`                 | `next` |
  | ---------------------- | -------------------------------------------------------------- | ---------------------- | ------ |
  | `local`                | the device always answers this name itself (§5.5)              |                        | null   |
  | `own`                  | the board's own lookup (`client` 127.x.x.x) skips every rule   |                        | null   |
  | `ban`                  | the client is banned                                           |                        | yes    |
  | `profile_pause`        | the internet of the client's profile is paused (§5.11)         |                        | yes    |
  | `bedtime`              | a bedtime of that profile                                      |                        | yes    |
  | `profile_allow`        | an allow rule of that profile                                  | the name in the rule   | yes    |
  | `profile_block`        | a block rule of that profile                                   | the name in the rule   | yes    |
  | `service`              | a service that is blocked for that profile                     |                        | yes    |
  | `safe_search`          | safe search or YouTube's restricted mode of that profile       |                        | yes    |
  | `private_relay`        | iCloud Private Relay, which every profile turns off            |                        | null   |
  | `rewrite`              | a DNS rewrite (§5.7)                                           | the entry, with `*.`   | yes    |
  | `paused`               | blocking is paused                                             |                        | yes    |
  | `device_pause`         | the list is paused for this device (§5.12), `secondsLeft`      |                        | yes    |
  | `allow`, `allow_until` | a custom allow rule, for good or for `secondsLeft` more (§6.1) | the name or pattern    | yes    |
  | `block`                | a custom block rule                                            | the name or pattern    | yes    |
  | `blocklist`            | the main list (which of its sources had the name isn't known)  | the listed name/parent | null   |
  | `rebind`               | the answer points into the home (§5.13), `leadsTo`             |                        | null   |
  | `no_address`           | the answer is `0.0.0.0` or `::` (§5.13), `leadsTo`             |                        | null   |
  | `private`              | none of those, but `.lan`, `.internal` or `home.arpa` (§5.5)   |                        | null   |
  | `none`                 | nothing                                                        |                        | null   |

- **The answer** (§5.13): for a name that would be forwarded, the report looks at the answers of type A,
  AAAA and HTTPS that the cache has now (`ResponseCache::peek()`, which changes nothing there).
  `"leadsTo":"x.tracker.example"` in a verdict: `by` and `rule` are about that name, not the one asked
  for. `"noAnswer":true` at the top: nothing is cached, so the next answer may still be refused. The
  query log knows what happened.
- The layers of a profile also have `profileId`, `profile` (its name), `service` ("TikTok"), and
  `until` (Unix time) with `untilText` ("07:00", a day or more away "Mon 07:00") if an end is known. A pause that ends in a bedtime also
  has the end of that one, as `"then":{…}`.
- `next` is what would decide without that ban, rewrite (all of them), pause or that one
  custom rule: a second rule for a parent, or the blocklist behind a custom block rule.
- `"rulesOff":true` at the top: the last start left the custom rules on flash (§4.3). The rest
  of the answer is what queries get now, without any of them.
- `"profilesIncomplete":true` at the top, for any client: the saved profiles couldn't be read
  completely (§5.11), so a limit that the owner expects may be missing.
- `"bansIncomplete":true` at the top, for any client: the same for the saved bans (§5.9).
- **It can't disagree with real queries by design:** `diag::explain()`
  (`lib/core/diag/why.*`) has no order of its own. It runs `dns::planQuery()`, as
  `DnsService` does, on sources that note who answered (`app::WhySources`: the same
  matcher, rewrites, bans and pause) and runs it again with the decider left out.
  `Matcher::match()` is one function for both; only the report passes it a
  `MatchTrace`. A native test compares report and queries over random rule sets.
- It counts nothing, creates no client entry, sends nothing and is not in the query log. The
  verdict on the name is for a query of type A.
- It doesn't know the names of §5.10, which are answered before all of this.

### 5.9 Devices: names and bans that follow them

`lib/core/clients/device_store.*`; `app::ClientTable` adds the locks. A name, a type and a ban
belong to the hardware address (MAC) once it is known, until then to the IPv4 address. Each keeps
two addresses: the one it was **made for**, which only the owner changes, and the **last known**
one. Nothing a device does removes an entry.

- **Finding the MAC.** A device asks the network for our MAC before its first query, and lwIP
  notes the sender in its ARP table. So `checkBanned()` reads that table before it decides: on the
  first lookup from an address, and when the last check is over 2 s old. After a miss it tries
  again after 200 ms, 10 times, then every 2 s. Nothing is sent, and between checks a query costs
  one lookup in the client table.
- **A banned device with a new address** is blocked from its first lookup if lwIP knows its MAC
  then. If not (the table has 10 entries; the 200 µs were over), its lookups pass until our first
  answer made lwIP ask for the MAC and the next check found it: normally 200 ms, after 10 misses 2 s
  per try, plus the time until it asks again.
- **An address taken over by another device** is free of the ban at once if nobody used it for
  2 s, else within 2 s. A device whose MAC isn't known (yet) counts as the one that was last at
  its address, unless that one has been seen elsewhere. The owner's changes there never touch the
  absent device's entry.
- **Behind another router** the MAC is never seen: everything goes by address there, as in v0.10.0.
- **Several devices behind one MAC** (a repeater, a second router). They look like one device that
  changes its address: the second one inherits the ban at first. The MAC counts as `shared` when
  - two addresses were both left and came back within 10 minutes (A, B, A, B), or
  - the same short round trip (A, B, A: back within 10 minutes) is made twice in 24 h. That finds a
    device that asks seldom while the other asks often. A fifth one to the same address from other
    addresses counts too: several devices that ask seldom.

  Then a name or ban is for the address it was made for, as in v0.10.0, whatever device is there: a
  stranger who gets that address is blocked as long as the ban stands. A device that only changes its
  address, also a few times and back, stays one device. `mac=` is refused for a shared MAC (400), and
  `key` is `ip` in `/api/stats`. Sharing isn't noticed, and the ban goes to whoever asks, while
  no device behind the MAC comes back within 10 minutes: for days, or for good, with ten that each
  ask every 15 to 45 minutes. A
  device that asks less than about twice a day stays blocked while the banned one is active: its
  round trips are more than 24 h apart. The way out, both devices used in turn within 10 minutes,
  lasts until `shared` ends: after a day in which only the banned one asked, the other can be blocked
  again.

- **`shared` ends** after 24 h in which only one address was used, if every ban on that MAC was made
  for that address (every name, if there is no ban). Else the device still there would inherit the
  ban of one that is switched off. The 24 h start again at every boot, so with a daily restart it
  never ends. The cost: a single device taken for a repeater that stays at another address is
  free there until it uses the old one again or the owner bans it there. That includes somebody
  who switches addresses back and forth on purpose. As only the bans decide, a name made for
  another address can show on the wrong device afterwards, until both have taken turns again. The ban
  isn't affected.
- **Banned behind a repeater, then moved to the main access point** before the MAC is known to be
  shared: the banned device is free there, and the next one behind the repeater inherits the ban. With
  only one left there that is **for good**: it can't be told from one device with a new address. The
  owner unbans the wrongly blocked device and bans the right one at its current address.
- **From the main access point to a repeater with its own MAC** and back: a ban made at the main one
  belongs to the device's MAC, so the device is **free behind the repeater**, where v0.10.0 blocked the
  address. The repeater's MAC at that address can't be told from another device that got it. A
  shared entry holds in both places.
- **Limits of the idea.** Phones use a private MAC per network and keep it at home. One that
  changes it (some do daily or every two weeks, if set so) appears as a new device without name and
  ban. Whoever changes the MAC on purpose escapes a ban, as changing the IP address did before.
- **Counters.** The client entry, the chart counters (`clients::IAddressChanges`) and the query log
  filter follow a device. Log records keep the address they came from; the filter knows the
  current and the last 7 addresses with their times.
- **Files.** `/devices.txt` has one line per device: MAC, last address, address made for, `shared`, type,
  name (`-` for unknown), the name last up to the line end, which it can't contain. `/banned.txt` starts
  with plain addresses, all that v0.10.0 reads; `#<mac> <last> <made for> shared|-` lines follow.
  The owner's changes are saved first and applied second. MACs and addresses found out are
  saved at most every 10 min. If `/devices.txt` can't be read, `devicesIncomplete` is true in
  `/api/stats` and names can't be changed until a restart, an import with `devices` or
  `POST /api/devices/reset` (as for rewrites, §8.1). The same for `/banned.txt` with `bansIncomplete`,
  `bans_incomplete` in `/api/health` and `POST /api/bans/reset`: the whole lines that could be read
  apply, so those devices stay banned, but one whose line was lost is free. Both flags are also set if
  there was no memory for the table or for reading: nothing applies then. The reset reads the file once
  more and keeps the better of the two reads.
- **Damaged lines.** In `/banned.txt` a `#` line that doesn't parse, a plain line that is no address and
  anything over the limits count as bans that couldn't be read; empty lines, duplicates and addresses that
  no device has (0.x, 127.x) don't. `/rewrites.txt` is checked in the same way, its size too; a rewrite for a name that newer firmware answers itself, or whose end has
  passed is no damage. For names it is only logged: a lost one lets no device online. There is no checksum: a
  changed digit that still makes a valid address, MAC or domain **stays unnoticed**.
- **A lost `#` line** leaves the plain address, which another device can have by now. So while `bansIncomplete`
  is true, no ban without a MAC gets one: tied to the wrong device, it would stay with it for good. What is
  given up: until the reset or an import, a device banned by address only gets out of its ban by
  changing its address. Bans with their `#` line follow their device as always. A ban can still be on the
  wrong device, and after the reset it belongs to whoever has the address: the owner has to look through
  the list. The `#` lines can't come first, as v0.10.0 reads only 576 bytes.
- **Later formats** only append fields to the `#` line, which this firmware ignores. Any other new kind of
  line would count as damage after a rollback.
- **Going back to v0.10.0:** it bans by the last known address of each device (a new
  one counts after an hour and is saved within 10 min). A device without a known address, because
  another one has it now, is **not banned there**. Names are ignored. When it changes a ban it
  writes addresses only; those apply here again and move to the MACs. If another device behind a
  repeater holds a ban at that moment (above), such a change makes it that device's for good.
- **Limits:** 32 bans, 96 names of up to 32 characters (UTF-8, no control characters or line
  breaks), 96 devices seen since boot. A name can't have characters that turn the writing
  direction or have no width (except U+200C and U+200D, which Persian and emoji need), and needs one that
  can be seen. The page shows the address next to names that still look alike (`label()`). A name saved by
  firmware that allowed them, also in a settings file, is read without them (`parseSavedDeviceName()`).

#### Found names and types

`clients::DeviceFinder` (setting `find_names`, on by default) finds a name and a type for devices the owner gave
none. They are **claims**: anybody at home can send them in the name of another device. So they are only shown
(`found` and `foundType` per device in `/api/stats`, left out when there is none). They never get into
`/devices.txt`, a ban, a profile, a rule, `/metrics`, `/api/summary`, the settings file or the copy for a second blocker.

- **DHCP.** A device that joins sends a DISCOVER or REQUEST to everybody. `platform::LanListener` has a raw lwIP pcb on
  port 67 for it (no socket, nothing is ever answered), only as a station: during the setup the port belongs to the
  hotspot's DHCP server, which doesn't notice if it can't have it. Used are the host name (option 12) and the program
  (option 60), not the list of options asked for (55): Android's and others' lists change with each version.
  A request with an option that is cut off, or there twice, is dropped whole. Renewals go to the router alone, so a device
  is heard when it joins.
- **mDNS.** One question per minute from a port of our own, for the next of nine services (`kServices`). Answers to such a
  question come to that port (RFC 6762 §6.7), so nothing is heard of other traffic. An answer counts for 3 s, with the id
  of the question, from port 5353, and for the device that sent it: the MAC in front of the packet must be the one that last asked us for a
  name from that address, as another device can have the address by now. An answer whose A records name only others comes from a
  sleep proxy. HomeKit and Matter only tell "smart home": a hub answers once for each bridge, with a name each. **Not the mDNS component's own query**: it keeps every address and text it receives in internal RAM until the
  result is freed, without a limit, and `loop()` can stand still for minutes.
- **From lwIP's thread** a packet is copied into a queue in PSRAM (`PacketQueue`): 8 of each kind, 16 per second, dropped when
  full, too large or during a list download. What can't be a DHCP request, or has not the id of our question, takes no place. `loop()` takes at most 4 of each kind per round. No DNS task ever takes the
  lock of the table.
- **Which name:** each source has a fixed rank, DHCP the lowest, so two sources never take turns. Two printers of one
  computer can, at one write per hour. A name loses the
  usual domain of a home network (`.local`, `.lan`, `.fritz.box`, …), and of a host name "Acme-Nova-5" becomes "Acme Nova 5". It passes the rules for saved names; words such as
  "localhost", "SpotifyConnect" or "android-1a2b3c4d" are no name. A name is never guessed.
- **Which type** is often a guess, by two small tables (`kWords`, `kClasses`): service or model > word in the name, or a DHCP
  program that only computers have > "plays Spotify" (speaker) > Android (phone) > embedded Linux and known makes (`smart`).
  Only a surer one replaces another. If the same source gives another name, its type counts anew, and a type
  that a word in the old name told goes. "switch" is no word for a
  console, as most of them switch a light.
- **The table** has 96 entries by MAC. 8 places are kept for strangers, MACs that haven't asked us for a name: a new device
  sends its name before its first lookup. A stranger only pushes out strangers, so a flood of made-up MACs only pushes out its
  like. A device that did ask pushes out the one of these not heard for longest, if there are 88: that can be one that is always on, as it is only heard when it joins or answers mDNS. Whoever also makes lookups with
  made-up MACs and addresses can push out real names. Several devices behind one MAC (`shared`) get nothing from mDNS, and nothing is shown.
- **`/found.txt`** (`util::SafeFile`): MAC, rank of the name, how sure the type is, type, name. Only devices that asked us for a name, written
  5 min after the start at the earliest and at most once per hour, if something changed; also before a planned restart. What can't be read is left out.
- **Switched off,** no packet is taken from that moment, and table and file are deleted at once. The next round of `loop()` closes the
  ports, and tries again every minute if the file couldn't be deleted.

### 5.10 "Is it working?" (`POST /api/check/start`, `GET /api/check`)

Tells a browser whether its own lookups reach the blocker. The page starts a check, asks for six
one-time names `<id>-1.<zone>` to `<id>-6.<zone>` and then reads which of them arrived, and from
which address.

- **"Seen" means "this lookup reached the blocker"**, nothing more. Secure DNS may have failed
  for a moment and the browser fallen back; a second DNS server may be set but not in use now.
  "Not seen" doesn't say why.
- **Only type A counts.** A browser that has an IPv4 address (it opened the dashboard with it) always
  asks for A, and mostly for AAAA and HTTPS too. With two DNS servers in turn, "any lookup of the name
  arrived" gives a false 6 of 6 in 18 % of the checks, and in 45 % with HTTPS; A alone in 1.6 %. The other types get the same reply as ever.
- **A fetch that succeeds is strong evidence of another DNS server.** The blocker never gives a real
  address, so an answer means the browser probably got one elsewhere, even if all six lookups arrived too
  (systems that ask two servers at once and take the first answer). The page counts these; the board
  can't see them. In Chrome 159, 42 of 42 fetches that got GitHub's address succeeded (an opaque 404,
  after 0.34 to 0.53 s). It is no proof: some browsers connect to 0.0.0.0, where a computer's own web
  server on port 80 answers, and an HTTP proxy looks names up itself. A fetch that fails proves nothing.
- **With two blockers the other one may get part of the lookups**, or all of them. The page can't tell that
  from a foreign DNS server, so with two it never advises to remove one. `follow: "main"` only means that a key exists:
  a second blocker counts if it asked in the last 30 minutes (`main.seen`, read just before the verdict). Otherwise
  the page names both cases and gives no green tick.
- **The zone is `check.<host of UPDATE_BASE_URL>`**, so a fork uses its own. Only names below it
  are special; the host itself (updates, blocklists) resolves as ever. An IP address as the
  host (local test builds) means no check: 503.
- **The names must exist publicly**, as GitHub Pages' do: it has addresses for everything below
  `<owner>.github.io`. A reserved zone would lie. Firefox in its usual secure DNS mode asks the
  normal DNS server again when the secure one says NXDOMAIN (`MaybeRetryTRRLookup()` in
  `nsHostResolver.cpp`): names in `.test` or `.internal` would reach the blocker although real
  ad names, which exist, go around it. Besides, OpenWrt's dnsmasq doesn't forward `.test`, and
  Unbound answers `.test` and `home.arpa` itself.
  - The price: when lookups bypass the blocker, the browser asks GitHub Pages for a random name.
  - If GitHub ever stops answering for such names, Firefox could show "works" wrongly. The daily
    workflow looks one up and turns red (`check-names` in `blocklist.yml`). A fork with its own
    domain needs a wildcard DNS record `*.check.<host>`, and its own look at it. It has to point at a
    web server of the fork's owner, never at GitHub: others could claim names below it for their Pages,
    [also if the domain is
    verified](https://docs.github.com/en/pages/configuring-a-custom-domain-for-your-github-pages-site/verifying-your-custom-domain-for-github-pages).
- **Before the policy and every counter** (`DnsService::processQuery()`): a check works while
  blocking is paused and for a banned device (the answer says both), and it is in no
  statistics, chart, client entry or log. Never cached or forwarded.
- **Reply:** a name of a current check gets a blocked name's (0.0.0.0, ::, NODATA for HTTPS; TTL
  10 s, no EDE), and normally nothing listens there. A router with rebind protection may drop it; the lookup
  has arrived by then. NXDOMAIN would make some systems try the name with a search suffix.
  Everything else in the zone gets NXDOMAIN.
- **Bounds:** 4 checks of 60 s in internal RAM (`sizeof(diag::DnsCheck)` < 512 bytes, tested), one
  more replaces the oldest. Other names cost one length check and one comparison of the suffix.
  Only names with the form of a check's take the lock, which is held for a scan of the 4.
- **The page** (`src/web/page/check.js`) decides when all six arrived and no fetch is open, else after 6 to
  8 s. It then looks at pause, ban and blocklist first, as arriving isn't blocking, and says that
  lookups reach the blocker only if nothing points elsewhere.
- **Trust:** ids have 62 random bits, and a wrong one gets the same NXDOMAIN whether or not a
  check runs. A LAN host can forge a sender, so the result is a hint for the owner and permits
  nothing. The board's own lookups (127.x.x.x) never count.

### 5.11 Profiles for some devices

`lib/core/family`. A **profile** ("Kids") limits the devices that belong to it: rules of its own
(at most 64, 3 KB of text), blocked services, safe search, YouTube's restricted mode, up to 8
bedtimes, and a pause ("no internet until 18:00", at most 7 days, or until it is ended). At most
8 profiles and 96 devices; every other device is in the built-in "Everyone" (id 0), without
limits.

**Order**, after the ban and before everything of §5.7 and §6 (`dns::decidePolicy()`,
`family::judge()`). A limit never opens anything: only an allow rule of the profile lets a name
through that is blocked for everyone.

1. iCloud Private Relay (`dns::isPrivateRelay()`): NXDOMAIN for every profile, also an empty one: a
   pause can come at any time. The option in §5.5 and allow rules don't change that. Other relays and VPN apps aren't recognised;
2. pause or bedtime: blocked, but for names that a device needs to see that the network is there
   and to set its clock, the mobile operator's calls over Wi-Fi (`.pub.3gppnetwork.org`), and the
   blocker's own host name (`essentialName()`, `ProfileStore::begin()`). `www.google.com` stays
   closed, so a phone may still switch to mobile data;
3. an allow rule of the profile: neither its own block rules and services nor the lists count;
4. a block rule of the profile;
5. a blocked service;
6. safe search, also for a name that step 3 allows; but if the rules or lists for everyone block the
   name and the profile doesn't allow it, it stays blocked. A DNS rewrite for the name wins over safe
   search, wherever it leads: that is the owner's own choice;
7. nothing: as for everyone. A DNS rewrite also answers a name that step 3 allows.

Pausing the blocker (§6) or one device (§5.12) doesn't open any of these: those buttons are for ads. Names that the device
answers itself (§5.5) come before all of it.

- **Bedtimes** are weekdays of the start, a start and an end; an end that isn't later is on the next
  day, the same time is 24 hours. `bedtimeAt()` turns each into two moments, so clock changes and
  half-hour zones need no rules of their own: a time that the clock skips is the moment it jumps, a
  time that comes twice is the first one. Until the clock is set no bedtime and no timed pause
  applies: the internet stays on. A pause that ends more than 7 days ahead was made with a wrong clock: it
  is over, and `learn()` takes it out of the file.
- **A blocked device** gets the reply of a blocked name (§5.2), in a bedtime or pause with a TTL of
  10 s (`dns::kPauseTtl`), whatever `blocked_ttl` says: devices keep that answer, and the internet
  should be back soon after the end.
- **Answers for a device with a profile live 60 s at most** (`dns::kProfileTtl`), whatever is in the
  profile: local, cached and forwarded ones, so that a change or a bedtime applies within a minute. The cache keeps the real
  TTL, so upstream sees no more queries; the device asks up to TTL / 60 times as often for a name
  in use (300 s: five times). Devices without a profile get what they always got.
- **What DNS can't stop:** a device keeps addresses it has looked up until their TTL ends, open
  connections go on (a film, a game), and mobile data, a VPN, fixed addresses in an app and an app's
  own encrypted DNS never ask the board (§14).
- **Devices** are known by MAC or, until that is seen, by IPv4 address: `learn()` turns an entry by
  address into one by MAC and notes the address where a MAC was last, which decides after a restart
  until the MAC is known again. A known device at a new address is at "Everyone" for its first lookups,
  until its MAC is found there (about 200 ms), and may keep those answers for their full TTL. Several devices behind one MAC (a repeater) go by address only,
  with the rules of §5.9. What is learned applies at once. It is saved at once only when an address
  gets its MAC, once per device; other moves wait for the next edit or an hour, so that a device
  that changes its address all the time can't wear out the flash.
- **Services** are names in flash, sorted by hash at compile time, each with the services it belongs
  to (`services.cpp`: source, date and what is left out on purpose). A name of two services
  (`fbcdn.net`) is blocked if both are; an entry without a service is an exception
  (`accounts.youtube.com` is part of every Google sign-in). A name that leads to one of a service is blocked with it
  (§5.13): Facebook takes `www.meta.com` and `www.oculus.com` (Quest) along. The most specific entry decides.
- **Safe search** sends the exact names that Google, Bing, DuckDuckGo, Pixabay, Brave, Ecosia and YouTube publish
  to the address that they publish, as an alias (§5.7): every query type, AD clear.
  `html.` and `lite.duckduckgo.com` have no such address and are blocked with it. Qwant and Yandex
  publish no name to use, so they and all other search engines are not filtered.
- **Hot path:** the profile of a client is looked up once and kept with it while
  `ProfileStore::generation()` stays the same. "Everyone" costs one comparison. For the others:
  one lock, and per parent of the name one hash and at most 7 + 7 + 8 steps of binary searches; no
  allocation. Bedtimes are not reckoned here: `tick()` does that every few seconds outside the
  lock and stores the result.
- **An edit** copies the table (36 KB, PSRAM), changes the copy, saves it and then swaps a pointer,
  so a failed save changes nothing. `/profiles.txt` is a text file like the others: what can be read
  of a damaged one applies, and edits are refused until `POST /api/profiles/reset` or an import
  replaces it. Meanwhile limits may be missing: `profiles_incomplete` in `/api/health`,
  `family.incomplete` in `/api/stats`, and the settings file goes out without the profiles.
- **API** (`src/web/dashboard_family.cpp`; the input rules and the JSON are in
  `lib/core/family/profile_json.*`): `GET` and `POST /api/profiles`, `POST /api/profiles/remove`,
  `/pause`, `/device`, `/reset`. An id is used again after a removal, so an edit can carry the name
  that the page knows (`was`): another one is 409. `ProfileInput` (5.6 KB) is in PSRAM, not on the web
  task's stack.
- **Query log and charts** say `"by":"profile"` or `"closed"` (§4.4). A closed name counts as blocked,
  but not among the most-blocked names. Password reset and "forget Wi-Fi" don't touch the profiles.
- **New devices are at "Everyone".** A setting "new devices get the profile …" would need an entry for
  every device that is at Everyone today (there is room for 96), and a TV or router that changes its
  address would suddenly be limited.

### 5.12 Help page (`/help`)

For people at home without the dashboard password: pause the block list for the own device for 5
minutes, or ask the owner to unblock a site. Setting `help`, off by default; also off while no
dashboard password is set. `lib/core/help` has the logic (`HelpDesk`: the tables; `help_page.*`: rules,
words, JSON; `help_service.*`: what is true for the device that asks, and what an answer may change;
`list_pause.h`: the question of the DNS path), `src/web/dashboard_help.cpp` the HTTP part, which decides nothing,
`src/web/help/` the page.

| Route                                    | Login | What                                                            |
| ---------------------------------------- | ----- | --------------------------------------------------------------- |
| `GET /help`                              | no    | the page; off: 403 and a short page without a script            |
| `GET /help/state?k=<key>`                | no    | the own address, its pause, and the requests made with this key |
| `POST /help/pause` (`on`)                | no    | 1 starts, 0 ends the pause of the device that asks              |
| `POST /help/ask` (`d`, `k`)              | no    | a request for site `d`                                          |
| `GET /api/help`                          | yes   | requests, oldest first, and paused devices                      |
| `POST /api/help/answer` (`id`,`name`, …) | yes   | `hour`, `always`: also an allow rule; `no`, `done`: only a word |
| `POST /api/help/clear` (`unknown`)       | yes   | removes all, or only those of devices without a name or profile |

- **The pause** skips the main list only (`Matcher::blocks(…, rulesOnly)`): bans, everything of §5.11, rewrites
  and the owner's block rules stay. Those rules are a decision about a name, the list is a guess about
  ads. Answers live 60 s at most meanwhile, so ads are gone again a minute after it.
- **Asked again at every lookup** (`help::listPaused()`): is the device behind this address still the one that paused, and does its
  profile still allow it (`helpPause`, line `h <id>` in `/profiles.txt`, default no; without a profile yes)? A device whose MAC isn't
  known yet can't start one. While the profiles can't be read completely nobody has a pause.
- **Hot path:** nobody paused costs one atomic read. Otherwise a short lock over at most 32 entries. No
  allocation.
- **An answer** is checked when it is given, not when it was asked for (`help::mayAllow()`): `hour` and `always` only if the main list blocks the
  name itself at that moment, and never if an own block rule or a limit of the profile is in play, also for a name below it. The
  own block rules must be complete and in use first (`BlocklistManager::completeRules()`): after a failed start they are on
  flash and off, and the allow rule would bring them back with itself on top. If they can't be read: 507. The
  rule is saved first; if that fails the request stays open. What the dashboard shows about a name leaves out pauses,
  bedtimes and bans (`help::LastingSources`): a site must not look open because the device has just paused the list.
- **Limits:** 4 pauses and 5 requests per device and hour, 2 waiting per device, 16 requests, 32 devices with
  a count in each of two tables. Devices without a name or profile get half of the places at most. Nothing that
  waits or counts is pushed out. A device is recognised by MAC or address, whichever matches. Requests wait 24 hours, those
  of unknown devices 2; answered ones stay an hour.
- **While "1 hour" runs** the name is open, so what holds after it decides: `always` is possible if that is the main list,
  `hour` isn't. Somebody who asks again is told how long the site is still open.
- **No answer in the cache** (`WhyReport::noAnswer`, §5.13; `"noAnswer":true` at the request in `GET /api/help`): nobody can say then whether the name leads to a blocked one.
  So the request isn't told that the site is open, and `hour` and `always` are possible, after the look at the own block
  rules. For a name that was open anyway the rule changes nothing. But with `rebind` on it would also
  open a name with an address of the home, so then `always` is refused (409), also while "1 hour" runs, and only
  `hour` is possible. A name on the main list has no answer to look at before it is open, so there `always` stays possible.
- **Known or unknown** is worked out again (`help::refreshKnown()`) for the dashboard's lists, an answer and clearing, so that a
  name given after the request counts. A device that is away stays what it
  was, and so does a request made before the blocker knew the MAC: it may be from another device.
- **Paused devices** in `GET /api/help` are those that the DNS path treats as paused at that moment, each once.
- **The page sends only the host** of what was typed, as the browser reads it: paths, ports and letters such as ü are done
  there, and a long URL stays under the 512 bytes. A look that fails is tried again after 20 s and takes nothing away.
- **Clearing** (`HelpDesk::clear()`) also forgets the counts of unknown devices, as one host with many addresses can
  hold all places they get. Pauses that run go on, and known devices keep their counts.
- **The dashboard's own allow route** goes over such rules without a refusal, as there the owner decides, but its text
  names the rule (`rules::warnGoesOver()`).
- **Shared endings** (`sharedEnding()` in `help_page.cpp`) are a short list of our own, not the Public Suffix List
  (10,000 lines): incomplete on purpose, the owner sees the name as well.
- **All of it is in RAM** (9 KB, PSRAM). No route without a login writes to flash or to the log.
- **The key** is random, made by the page at the first request, and kept in that browser. Without it
  `/help/state` lists no requests, so two people at one device don't see each other's.
- **Shared addresses:** behind a repeater the IP addresses still differ. Behind a second router all devices are one: they share the
  pause. The address of the network's own router gets nothing, as it may stand for anybody.

### 5.13 A look at the answer

`dns::refuseAnswer()` (`lib/core/dns/answer_check.*`) looks at each answer to a forwarded query just
before a client gets it.

- **`cname`** (setting, on by default): a CNAME that leads to a blocked name is a tracker with a name of
  the site itself. Each target is judged as if it had been asked for: the rules and services of the
  device's profile, then allow rules, own block rules and the main list.
- **`rebind`** (setting, off by default, as it stops home servers with a public name): a public name with an address of the home. A website can use one to reach devices in the home
  from the browser (DNS rebinding).

**The cache serves everybody, a decision is for one device.** So the cache keeps what the upstream said, and
the check runs for every reply, from the cache or not, with the rules, profile, pauses and settings
of that moment. No decision is stored anywhere: there is nothing to flush after a change, and nothing that
could reach another device. An answer that was on its way while a rule changed gets the new rule.

The order:

1. The board's own lookups (127.0.0.0/8) get everything.
2. A name that the profile of the device allows gets every answer.
3. `cname`, the rules and services of the profile: they hold for every target, also while blocking is paused. As for
   the name itself, only an allow rule of the same profile lifts them.
4. A name with an allow rule for everyone gets the rest: the rule opens the main list and the own block rules for
   whatever the name leads to, and an address of the home.
5. `cname`, the lists: allow rules, own block rules, main list for each target that the profile doesn't allow. An
   allow rule for a target counts for that target only. Not while blocking is paused; while the device has
   paused the main list (§5.12), its hits don't count.
6. `rebind`: A and AAAA records of the answer and additional sections, `ipv4hint` and `ipv6hint` of HTTPS and
   SVCB records. One address of the home is enough. A pause doesn't change it: it isn't about ads, and the
   help page needs no login.

Not looked at: rewrites and safe search, as the owner chose the target (§5.7), and names that the board answers
itself (§5.5, §5.10).

- **All CNAMEs of the answer count,** in any order, without following the chain: a resolver only sends those
  that belong to it, and a client may read them in another order than we do.
- **Addresses of the home:** 10/8, 172.16/12, 192.168/16, 169.254/16, 127/8, 0/8, 100.64/10; `::`, `::1`,
  fc00::/7, fe80::/10, fec0::/10; and the IPv4 ones inside `::ffff:0:0/96`, `::/96` and `64:ff9b::/96`.
  100.64/10 is there because VPNs such as Tailscale use it for devices, and no public server has such an
  address. The home's own public addresses, IPv4 or IPv6, are not: the board can't tell them from
  others. Nor is `64:ff9b:1::/48` (RFC 8215): where the IPv4 address is in there depends on the network, and a
  resolver there may put every site into it.
- **`0.0.0.0` and `::`** aren't the home: DNS providers that filter answer so (`Why::kNoAddress`, `by` `no_address`).
  Refused as well, as they reach the device itself, but not counted in `dns.rebind`. If the answer also has an address
  of the home, that one is named.
- **Names that may have such an address** (`mayPointHome()`): a single label, `lan`, `internal`, `home.arpa`,
  `local`, `home`, `corp`, `intranet`, `private`, `localdomain`, which nobody can register; reverse names (`in-addr.arpa`, `ip6.arpa`), as an own resolver may add
  addresses to its answer; `plex.direct` and `direct.quickconnect.to` (Synology), where the name itself says the address. So an own upstream that knows
  names at home (`priv_rev` off) goes on working. If it also answers for a public domain with home
  addresses, that domain needs an allow rule.
- **The reply** is that of a blocked name (§5.2), for the question that was asked and with AD clear. For
  `rebind` and `no_address` it is NODATA for A and AAAA too: browsers on Linux and macOS reach the device itself at `0.0.0.0`,
  which is just what the check is against.
- **Counted once:** `decidePolicy()` had counted the query as allowed, `recordRefused()` moves it to the blocked
  ones. `/api/stats` has `dns.disguised` and `dns.rebind` since the start, both also in `dns.blocked`; a query
  that was forwarded first is in `dns.forwarded` as well. In the charts (§4.5) it is a blocked lookup of
  the name that was asked for.
- **Limits:** 16 targets and 512 characters of names per answer; what comes after isn't looked at.
  Without the second limit a chain of names with 124 labels cost 17 times a query for one such name,
  now 2 times. A label with bytes that no host name has shows them as `?`, and rules for its parents still match.
- **Hot path:** no allocation and nothing stored. An answer without a CNAME or an address of the home takes no lock.
  Otherwise the same short locks as the policy, one after the other. Measured on a Mac (`-O2`, a list of 200,000 names), next to about
  100 ns for the policy, the cache lookup and the reply together; on the board not yet:

  | Answer                | `cname`          | and `rebind`     |
  | --------------------- | ---------------- | ---------------- |
  | an address, no CNAME  | +7 ns            | +45 ns           |
  | 4 addresses, no CNAME | +18 ns           | +56 ns           |
  | 2 CNAMEs, 4 addresses | +255 ns (490 ns) | +290 ns (535 ns) |
  | 5 CNAMEs, an address  | +360 ns (710 ns) | +400 ns (750 ns) |

  In brackets: a device with a profile.

- **What it can't see:** a site that passes the data on from its own server, without a CNAME. An HTTPS record can
  also name another host (`TargetName`): the browser looks that one up itself, and it is judged then.

---

## 6. Blocklist

### 6.1 Format and index

- **Hash:** FNV-1a 64-bit over the lowercase name without a trailing dot,
  truncated to **48 bits**. Upstream used 40 bits; 48 bits gives 256× fewer false
  positives for the same 16-bit prefix layout, with an aligned 4-byte suffix.
  - At 1M listed names, the chance that a random unlisted name collides is
    1M / 2⁴⁸ ≈ 3.6 × 10⁻⁹ per hash check, versus ≈ 9 × 10⁻⁷ at 40 bits.
  - A collision only over-blocks, and the allowlist fixes it.
  - Collisions within the list itself are reported by `build_blocklist.py`.
- **Bucketed prefix index** (the idea from upstream issue #3, adapted): the top 16
  bits pick one of 65 536 buckets. A table `uint32 bucket_start[65 537]` gives each
  bucket's range in a sorted array of 32-bit suffixes. A lookup is one table read
  plus a short scan or binary search, averaging about 15 entries per bucket at 1M.
  The bucket bounds are exact, which removes upstream's `MAX_RANGE` false-negative
  bug (W6).
- **File layout** (`/blocklist.bin` on LittleFS):

  ```
  offset size  field
  0      4     magic "ADBL"
  4      1     format version = 2
  5      1     hash_bits = 48
  6      1     prefix_bits = 16
  7      1     flags (reserved, 0)
  8      4     entry count N (LE)
  12     4     CRC-32 of everything after the header (LE)
  16     8     build time, unix seconds (LE)
  24     8     reserved (0)
  32     4*65537  bucket_start[] (LE, monotonic, last == N)
  ...    4*N   suffixes (LE), sorted ascending within each bucket
  ```

  At 400k names the file is about 1.86 MB; at 1M names, about 4.26 MB.

- The whole file is read into one PSRAM buffer and queried in memory, so the DNS hot
  path does no flash I/O. The same format can also be queried straight from the file
  (`FileIndex`: two small reads per hash); that is only used during a
  swap when PSRAM can't hold the old and the new list at once, and until a restart if the new one
  doesn't fit after that either (§6.3).
- **Upstream's 40-bit list format is not accepted** (48-bit hashes can't be derived
  from it, the names are not in the file).
- **Matching:** for `a.b.ads.example.com` we check `a.b.ads.example.com`,
  `b.ads.example.com`, `ads.example.com` and `example.com` (never the bare TLD).
  Unlike upstream, **no `www.` stripping**: parent matching already covers
  `www.` subdomains, and stripping over-blocked listed `www.` hosts.
- **Custom rules:** a block set and an allow set (≤ 1000 entries each: sorted
  hashes for lookups and the list's text, both in PSRAM; the file holds the same text).
  The allow set is checked first.
  Allowing `x.example.com` exempts that name and its subdomains even if a parent
  is listed. This fixes upstream's limitation that `@@` cannot carve out a
  subdomain.
- **Patterns** (`blocklist/pattern_set.*`): a custom rule can have `*`, which stands for any characters,
  dots too, or none. `ads*.example.com`, `*doubleclick*`, `*.xyz`. At most 32 per list, apart from the 1000, and
  100 characters each, two of them letters or digits. They are lines of the same two files and entries of the same lists.
  - **Meaning:** the end of a pattern is the end of the name. One that starts with a character may begin
    at the start of any label, so that it covers what is below it, like every rule. `*.example.com` is therefore
    no pattern but the domain, and `*.ads*.com` is kept as `ads*.com` (`rules::normaliseRule()`).
  - **Order:** allowed names, allowed patterns, blocked names, blocked patterns, the main list. So a name on
    the allow list is the exception to a pattern on the block list.
  - **Time:** every query that no allow rule decides is compared with them under the matcher's mutex, and whoever
    asks chooses the name. A plain search took more than 25 ms for 64 patterns in the worst case (measured). So
    the parts between two stars are found with Knuth-Morris-Pratt: the steps per pattern are at most about
    twice the length of the name, whatever the pattern. No regular expressions for the same reason.
  - **No pattern** in profiles, in rules with an end and on the help page. A request there is refused if a pattern blocks the site, or
    if its fixed end lies below it (`rules::goesOver()`). `*casino*` could fit something below any site, so it stops no
    request: with `shop.example` allowed, `casino.shop.example` is open too.
  - **Older firmware:** 1.0.0 leaves the lines out when it reads the files, and its next change of that list
    removes them. Its settings import refuses a whole file for one rule that is no domain, so a file has
    patterns under keys of their own (§8.1).
  - **The page** shows before it saves which of the remembered lookups fit, and warns if they are many. It asks
    `/api/log` for the part of the pattern with the most letters and digits (at most 800 records) and compares by itself (`starFits()` in `data.js`, the same table
    of cases as the native test).
- **Allow rules with an end** (`rules/timed_allow.*`): `POST /api/rules/add` with
  `list=allow` and `s` = 60 to 86400 seconds. At most 32, apart from the 1000; they are in
  `rules.allowUntil` of the stats (`d`, `s` seconds left, `wait`: until the clock is synced),
  not in a settings export. For the same name a permanent rule wins and replaces the timed
  one; adding a timed one again restarts its time; `/api/rules/remove` removes either kind.
  - **Hot path:** queries see no times. The active ones are merged into the published allow
    set. The Wi-Fi supervisor task starts and ends them every 2 s, not the maintenance task,
    which a blocklist download keeps busy for minutes. So one ends up to ~2.5 s late
    (measured: a 60 s rule ended after 61.3 s, and after 61.0 s in the middle of a rule
    import). Addresses a device has already looked up stay in its own cache for their TTL.
  - **An end needs no memory:** the rule's hash is taken out of the published set in place
    (`Matcher::dropAllow()`; lookups wait while at most 8 KB move), unless a permanent rule has
    the same name.
  - **A start needs a new set** (only a rule restored after a restart starts later than it is
    added). Without memory the old one stays: the name stays blocked, `rulesState.stale` is set,
    the allowlist card says so, and the supervisor tries again on every tick (logged once).
  - **During an edit:** saving a list takes seconds, and timed rules can start or end
    meanwhile. An edit therefore only makes room for the hashes before its save, or is refused
    with nothing changed (507), and fills them in from the lists and the table as they are
    after it (`RuleStore::take()`). What was saved always applies.
  - **The lock:** the supervisor is a watched task, and it takes `listsLock_`. That is never held
    across flash access, logging or a lookup, at most while the hashes are made. Measured with
    2 × 1000 long rules, when an end still made both sets again: held for 55 ms, 84 ms during a
    rule import; DNS answers meanwhile p50 6, p95 22, max 45 ms, none of 2,894 lost.
  - **A start without the custom rules** (§4.3) leaves these off too, as they are allow rules,
    while their time goes on. Whatever loads the lists brings them back with them, without
    those that are over; adding a timed rule is one of the things that load them.
  - **A damaged `/allow_until.txt`:** its whole lines apply; adding and removing timed rules is
    refused (507), the permanent ones work. `rulesState.timedIncomplete`, the allowlist card and
    `rules_incomplete` (§9) say so. _Try again_ on that card (`POST /api/rules/load` with
    `timed=1`) reads the file once more and, if it still fails, replaces it with the rules that
    the better of the two reads gave. Without `timed=1` (the other card) the file stays. What
    is lost is at most 32 allow rules that would have ended within a day; refusing them forever
    would be worse. Without the memory for the rules in it the file isn't given up (but a file
    that can't be opened counts as damaged whatever the cause, which can be a lack of memory
    inside LittleFS). The two lists are never given up like this (§8).
  - **Time:** the end is a monotonic time; wall-clock steps don't move it. For a restart
    `/allow_until.txt` holds `<name> <from> <until>` in Unix seconds:

    | Situation                           | The rule                                                     |
    | ----------------------------------- | ------------------------------------------------------------ |
    | restart                             | waits for the clock sync, then runs until `until`            |
    | restart, `until` has passed         | is dropped                                                   |
    | clock not synced when it was added  | lasts for this run only, also if the clock syncs later       |
    | clock steps in the run it was added | ends on time; `from` and `until` move along and are saved    |
    | restored, clock steps forward       | ends at the saved `until`, at once if that has passed        |
    | restored, clock steps back          | ends on time; the saved span moves back with the clock       |
    | clock before `from` after a restart | is dropped: the time that has passed is unknown              |
    | ended                               | leaves the file too, so a clock set back can't bring it back |

    A restored rule trusts only the saved `until`, which never moves later: the clock may
    come up wrong after a restart. If it comes up too early, but not before `from`, the rule
    runs on only until the clock is corrected; the next tick then ends it or sets the right
    rest. A clock that jumps too far ahead ends it early.

    One case remains: the clock was synced but ahead when the rule was added, and right
    after a restart, before anything corrected it in the first run. If the restart comes
    later than the clock was ahead (else `now` is before `from` and the rule is dropped),
    the rule runs to its saved `until`, so longer in total than its duration, by as much as
    the clock was ahead: less than twice the duration, and never past the saved end.

### 6.2 Validation (a download is rejected unless all pass)

1. HTTP 200 with a body (304 → "unchanged", see §6.3), via HTTPS with a verified
   certificate.
2. Content-Length (when present) ≤ the free space limit, and the body is fully
   received.
3. Header magic, version, `hash_bits`, `prefix_bits` and flags are as expected.
4. File size == 32 + 4·65 537 + 4·N, and N ≤ `max_entries` (fits the PSRAM budget).
5. The CRC-32 of the payload matches.
6. `bucket_start` is monotonic with last == N, and the suffixes are sorted within
   each bucket. This is checked during load, at O(N) cost, on the new buffer before
   it is swapped in.
7. N ≥ `min_entries` (default 1 000), which catches a source that silently
   shrank.

### 6.3 Daily update flow (02:00 local time)

```mermaid
stateDiagram-v2
    [*] --> WaitTimeSync
    WaitTimeSync --> Idle: NTP synced
    Idle --> Download: 02:00 local (+ random 0–10 min jitter)\nor "update now"
    Download --> Unchanged: 304 Not Modified\n(If-None-Match: stored ETag)
    Download --> Validate: 200, written to /blocklist.tmp
    Download --> Failed: network / HTTP / size error
    Validate --> Swap: all checks pass
    Validate --> Failed: any check fails (tmp deleted)
    Swap --> Done: rename tmp -> live, load into PSRAM,\natomic pointer swap, free old
    Unchanged --> Done
    Done --> Idle: record time + result + ETag in NVS
    Failed --> RetryWait: record error
    RetryWait --> Download: +1 h (max 6 retries, then next 02:00)
```

- **Time sync gating:** nothing is scheduled until SNTP reports a sync. The clock is
  then also checked for plausibility: year ≥ 2026.
- **Timezone:** `configTzTime(<config timezone>, ...)`, a POSIX TZ string (default
  `UTC0`); DST rules in the string are applied by newlib.
- **No double runs:** the scheduler stores the local date of the last successful
  run in NVS. The trigger fires only if `now ≥ today 02:00` and the last run date ≠
  today. A reboot at 02:05 therefore runs once, and a reboot at 02:30 after a
  successful run does not run again.
- **ETag:** we store the `ETag` from the last 200 response and send
  `If-None-Match`; a matching one gets a `304`. GitHub Pages, where the default list is, gives a
  file a new ETag with every deploy (next point). So the CRC in the downloaded header is also compared
  with the live list's, and an identical list is not swapped. A URL of a GitHub release download
  works too: it redirects (302, with a ~900-character signed URL) to
  `release-assets.githubusercontent.com`, which has ETags as well (checked 2026-10-15).
- **Published lists** (`tools/site_lists.py`): the daily CI run builds three, `blocklist.bin`
  (the default), `blocklist-balanced.bin` and `blocklist-strong.bin`, plus `lists.json` (schema,
  and per list id, file, count, size, build time). To the firmware each is just a list URL. A
  Pages deploy gives every file a new ETag, so as soon as one list changed, all boards download
  theirs again; the CRC check above then skips the swap. Two copies of Strong (1.77 MiB each)
  should fit in PSRAM together (budget: §11), so its update needs no file-backed bridge.
  Hagezi's lists have two addresses, both mirrors of that project; the second is asked if the first fails, has too few
  names, a copy older than 7 days, or one with fewer names than its header says. If a source of the default list fails, nothing is deployed and the published lists stay.
- **Flash space:** the temp file and the live file coexist. With about 7.9 MB of
  LittleFS, each may be up to about 3.9 MB (≈ 900k names). The updater checks free
  space before downloading. A failed install can leave the live file and `.old` behind,
  and a third large list doesn't fit, so `BlocklistUpdater::reclaimSpace()` runs before
  every download and before an upload writes `/upload.tmp`. It deletes stale temp files,
  then one of the two copies, only after fully validating the other (or finding both damaged):

  | Live file              | `.old`     | Removed                                   |
  | ---------------------- | ---------- | ----------------------------------------- |
  | valid                  | any        | `.old`                                    |
  | invalid (format error) | valid      | live, and its ETag; `.old` stays in place |
  | invalid                | invalid    | `.old`                                    |
  | read error             | any        | nothing                                   |
  | invalid                | read error | nothing                                   |

  `validateFile()` reports a read that stops short of the file's size as a read error,
  not as corruption. If the download or upload then fails, `.old` is the only copy: the
  list in memory keeps blocking, boot recovery restores the file, and the next update
  downloads without an ETag. (If the removed file was serving lookups itself, `.old` is
  loaded at once. If a swap or its rollback fails and nothing serves lookups any more, whichever
  valid file is left is loaded, live first.)

- **Uploads and updates exclude each other:** `beginUpload()` takes the update lock
  before the first byte is written and waits 1 s at most; during an update the upload is
  refused with "update in progress". The lock is released as soon as the file can't be
  opened or written, and otherwise when the web server reports the upload as ended or
  aborted (it always does, also when the client disappears). `util::HeldLock` makes the
  release safe to repeat.
- **An upload gets 5 minutes in total** (`util::UploadLimit`; firmware and settings files too), counted
  from its first file part. Then it ends: nothing of it is kept and the update lock is released. A client
  that is still sending usually gets a 408; one that only trickles usually gets no answer (below). The
  largest list needs about 100 s on a fast link (measured: 880,001 names in 102 s, with the rests between
  writes, §4.2) and 13 KB/s on a slow one; the firmware needs 6 KB/s. Checking and installing what has
  arrived doesn't count.
  WebServer delivers 1436 bytes at a time, so a client that sends a byte every few seconds would need
  hours to the next check. Therefore the Wi-Fi supervisor looks every 2 s and, when the time is
  up, shuts the socket down for reading. The library then gives up within its 5 s read timeout and the
  web task cleans up as after any aborted upload. It takes the connection for closed and sends nothing
  more. This is the one exception to "one task per socket" (§4.1): a lock makes sure that the web
  task hasn't closed the socket by then.
- **The swap (double buffering + atomic pointer):**
  1. Validate `/blocklist.tmp`.
  2. Rename the live file to `/blocklist.old`, then `/blocklist.tmp` → live.
     Keep `.old` until installation succeeds. On boot, a valid leftover `.old`
     with a missing or invalid live file is restored. If that rollback fails,
     subsequent updates preserve the backup rather than discarding it. A `.old` that
     can't be read at boot is kept too, with one exception: if the live file can't be
     read either, `recover()` deletes `.old`. That can lose a good backup, on purpose: a
     swap refuses to choose between two unreadable files, so a permanent read error
     would block every later update. With `.old` gone, a new list is downloaded.
  3. Allocate a new PSRAM buffer and read the file into it.
  4. `IndexHolder::publish()`: the holder has two slots and a reader count per slot.
     A reader increments its slot's count, re-checks the current slot, reads, and
     decrements. The writer fills the spare slot, switches `current`, waits until
     the old slot's count is zero, then frees it. Readers never take a lock; the
     handshake uses sequentially consistent atomics (a store-then-load pattern that
     acquire/release alone does not make safe).
  5. If PSRAM cannot hold both buffers, the device temporarily switches to the
     file-backed index on the new file, frees the old buffer, loads the new one,
     then switches back. Blocking never stops. If the new buffer doesn't fit even then
     (from about 550k names on: the old list's place is too small, and the buffers
     allocated after it split the rest), the list stays on flash until a restart, which
     loads it before those buffers. `/api/stats` has `"inMemory":false`, `/api/health`
     lists `blocklist_on_flash` (not while loading), and the dashboard offers the restart.
- A failed download leaves the old list active. If installation fails, restore a
  validated backup, or retain the validated new file when no valid backup exists.
  Clear the HTTP validator so retrying the same list still attempts installation.
  The dashboard shows the last attempt time, result, entry count, list build date
  and next scheduled run.
- **A requested run that fails** ("Update now", a new URL) is retried hourly like a
  scheduled one, even if today's run had already succeeded.
- **Following a change of list:** two fields of `blocklist` in `GET /api/stats` (the live view
  too). `downloading` is true from the request ("Update now", a different URL) or the start of a
  scheduled run until the result is recorded, checks and swap included, and false while waiting
  for an hourly retry. It lives in RAM, so a restart can't leave it on. `from` is the URL that the
  **loaded** list came from, `""` for an uploaded or unknown one. The URL setting can't tell: it is
  saved before the download, and stays if that fails. `from` is one NVS value, `bl_from`: the
  list's CRC and the URL (`update::ListOrigin`), written after "updated" or "unchanged" if it
  differs. It counts only while the list with that CRC is live, so a restored `.old` has its own
  URL again, and after a power cut between swap and write it is `""` until the next check, as
  after an update from firmware without it.
- **Uploaded list** (`update::ListSourceState`): a list uploaded on the dashboard stays
  until the user goes back to the URL. One 64-bit NVS value, `bl_src`: missing or 0 =
  URL; uploaded (no scheduled updates) plus the CRC of that list; or URL with a requested
  download that hasn't succeeded yet (it survives a restart), plus the time an uploaded
  list was left. `blocklist_stale` waits 48 h from that time too.

  | Event                                             | Source       | Download                              |
  | ------------------------------------------------- | ------------ | ------------------------------------- |
  | Upload installed                                  | uploaded     | requests older than the file dropped  |
  | Upload failed                                     | unchanged    | unchanged                             |
  | Upload ended (any way), no list is loaded         | URL          | requested                             |
  | Upload began, its repair left another list live   | URL          | normal schedule                       |
  | Upload failed, the backup (another list) is live  | URL          | normal schedule                       |
  | "Update now", or a different URL (form or import) | URL, at once | requested                             |
  | Same URL, or only the time                        | unchanged    | unchanged                             |
  | Any of these while the storage can't be read      | unchanged    | none (§8.5)                           |
  | Boot, uploaded, but no list can be loaded         | URL          | requested                             |
  | Boot, uploaded, but another list (CRC) is live    | URL          | normal schedule                       |
  | Download finished                                 | URL          | requests made since it started remain |

  _Order:_ requests are numbered. A download serves those made before it started; an
  upload replaces those made before its file had arrived (`installUpload()` takes the
  number then); a later request wins over the upload. Downloads and uploads never
  overlap: updates are locked out from `beginUpload()` to `endUpload()`.

  _Power loss:_ an upload is recorded after the swap, so one cut off in between counts as
  never confirmed (the URL's list replaces it at the next run). A new URL is saved
  before the source changes, so a cut there keeps the uploaded list. A request is cleared
  last, after the download is installed and recorded: a cut there only repeats it.
  The CRC check also covers a lost NVS write and older firmware that replaced the list
  (downgrade, OTA rollback). An upload that is installed but can't be recorded in NVS
  answers 500 "… not saved, a restart may replace it". If the new URL itself can't be saved, nothing changes (500).

---

## 7. Upstream resolvers

### 7.1 Strategy and chain

`ITransport` is the strategy interface: `connect()`, `send(query)`, `poll(reply,
timeout)`, `close()`, plus `pipelined()`. Implementations:

| Transport      | Endpoint (hard-coded IPs, no bootstrap DNS) | Verify name          | Notes                                                                                                      |
| -------------- | ------------------------------------------- | -------------------- | ---------------------------------------------------------------------------------------------------------- |
| DoT (RFC 7858) | 1.1.1.1:853, then 1.0.0.1:853               | `cloudflare-dns.com` | primary; pipelined                                                                                         |
| DoT            | 9.9.9.9:853, then 149.112.112.112:853       | `dns.quad9.net`      | backup; pipelined                                                                                          |
| DoH (RFC 8484) | 1.1.1.1:443, then 1.0.0.1:443               | `cloudflare-dns.com` | fallback if port 853 is blocked; HTTP/1.1 POST `application/dns-message`, keep-alive; sequential           |
| Plain UDP      | 1.1.1.1:53, then 9.9.9.9:53                 | —                    | last resort (first address of the primary provider, then of the secondary), only if `allow_plain_fallback` |

- **Quad9 is not offered over DoH.** Live testing showed that Quad9's DoH
  endpoint answers HTTP/1.1 with `505 HTTP Version Not Supported` (it requires
  HTTP/2), and this platform has no HTTP/2 client.
- **TLS on raw mbedTLS 3.6** (`platform::TlsStream`), not `WiFiClientSecure`; the
  blocklist download uses `esp_http_client`:
  - We connect to the IP and call `mbedtls_ssl_set_hostname()` with the provider
    hostname, used for both SNI and certificate verification. We verify the name,
    never the IP.
  - Certificates are checked against the ESP-IDF CA bundle already linked into the
    prebuilt mbedTLS (`esp_crt_bundle_attach`), with no extra files. At boot,
    `platform::installTrustedCaBundle()` copies it without the roots in
    `util::kDistrustedRoots` (exact common names; `util::filterCaBundle` keeps the
    subject order ESP-IDF binary-searches) and installs the copy with
    `esp_crt_bundle_set()`, which keeps a pointer (the copy stays in PSRAM). It covers
    DoT/DoH and the blocklist download. ESP-IDF keeps the bundle in one global that
    `esp_crt_bundle_detach()` clears (esp-tls calls it when an `esp_http_client`
    connection closes), and a plain attach then reloads the built-in bundle: every
    attach goes through `platform::attachTrustedBundle()` (sets the filtered bundle
    before and after attaching) and the download path reinstalls it on exit, so the
    global holds the filtered bundle or nothing (nothing fails verification). The
    upstream transports attach once at boot (`TlsStream::prepare()`, before any other
    task starts), so afterwards only the download's task attaches and detaches and no
    detach can land between the wrapper's set and attach. Known limit, unchanged:
    `esp_http_client` tries only the first address of a host (a GitHub download IP
    unreachable from the ISP fails that attempt; the hourly retry usually gets
    another). First entry: `emSign ECC Root CA - G3`
    (GHSA-6q48-6c7w-9gw2, compromised intermediates), 150 → 149 roots. If the format
    isn't understood (a future ESP-IDF), the built-in bundle stays and an error is
    logged. TLS 1.2 minimum;
    the prebuilt libraries have TLS 1.3 off, so sessions are TLS 1.2.
  - `CONFIG_MBEDTLS_HAVE_TIME_DATE` is not set in the prebuilt libraries, so
    mbedTLS never checks certificate validity dates. That is what lets DoT work
    before NTP has synced (no RTC). Once the clock is synced, `TlsStream` checks
    the server's own certificate against it after the handshake
    (`util::certValidity`, ±1 h slack) and refuses an expired or not-yet-valid
    one (`-0x2700`, logged). The dates of the other certificates are not checked: a server may
    send extra or old ones that aren't on the verified path. The blocklist download (`esp_http_client`) still
    relies on the CA bundle alone.
- **Pipelining:** each DoT query gets a fresh random ID and an entry in the
  in-flight table (32 slots). Replies are matched by ID and question, and may
  arrive out of order (RFC 7766 §6.2.1.1).
- **Keep-alive:** Cloudflare and Quad9 close idle DoT connections after about 10 s
  (measured). We do not keep a connection warm with dummy queries: the session is
  reopened lazily on the next query, using **TLS session resumption**
  (`TlsStream` drives mbedTLS directly on an lwIP socket and keeps the session with
  `mbedtls_ssl_get_session`/`set_session`, because `esp_tls`'s ticket API is not
  compiled into the prebuilt library). A full handshake (ECDHE + certificate chain)
  measured **~1.5 s** on the DevKitC-1 (9.9.9.9, 2026-10-15), and up to 2.3 s at 160 MHz (`cpu_mhz`), where a
  query has 3.3 s and a connect 3.8 s (`giveTimeForSlowCpu()`) instead of 2.5 s and 3 s; a resumed one skips the
  ECDHE and certificate cost _(verify on hardware: resumed handshake time)_.
- **Deadlines:** a query has 2.5 s from `submit()`, but at most 5 s from its arrival
  (`maxAgeMs`), and no connect is started for it once it is 4 s old (`maxConnectAgeMs`).
  `dns_up` connects for one query after the other, and without internet each connect
  takes 1 s: in an outage at a real home, lookups that waited in the queue failed after
  up to 14 s, long after their clients had given up. An older one still goes over a
  connection that is open; without one it gets SERVFAIL at once. That matters after a
  quiet time with a dead first upstream: the connection to the next one is open after
  about 4.5 s, and then answers the rest of the burst. Connects that are running can
  still add 1 s each, or up to 3 s if a handshake hangs. Lookups given up early don't
  count as failures of an upstream, as nobody was asked. So where only encrypted DNS is
  blocked, it takes longer until every encrypted upstream is Down and plain DNS (if
  allowed) takes over. In a simulation: no real change with a steady lookup per second
  (35 s), but about 2 min instead of 1 when lookups come in bursts every 10 s. Probably
  more common is a network that blocks only port 853: DoH works, but the four DoT
  connects before it use up the 4 s, so it isn't tried until enough of them are Down. In
  a simulation the first answer came after 37 s instead of 31 s with a burst every 10 s,
  and after 143 s instead of 87 s in a quiet home with one a minute. If the active
  upstream does not answer within 1.2 s, the query is re-sent once to the next healthy
  upstream. At the deadline the client gets SERVFAIL (upstream sent nothing, W8). A
  hedge counts as a failure only if the upstream sent no reply at all since the query
  went out: one that is answering other queries is slow, not down.
- **TLS connection limit:** at most `maxTlsConnections` (2) DoT/DoH connections are open
  at once (internal RAM, §11). A new one first closes the longest-idle one; if every
  open one has queries in flight, the query waits (and a hedge isn't sent). Found after
  a router restart and internet drop: the restored internet was slow, every query
  hedged, each hedge marked a working upstream down, a connection was opened to each
  upstream in turn and internal RAM ran out (failed handshakes, dropped packets) until a
  reboot. A TLS-stage connect error is logged with its mbedTLS code (`-0x7f00` = out of
  memory); `/api/stats` reports the largest free internal block (`heapBlock`).
- **Local internet outage** (every upstream fails at once, tested by unplugging the
  router's WAN cable): the failures are most likely our own connection, not the
  providers. While every upstream is Down, retries are capped at `outageProbeMs`
  (10 s) instead of backing off to 5 min, so lookups recover within seconds. The
  first answer after that resets the other upstreams to Unknown. Plain upstreams are
  only judged while plain fallback is in use, and go back to Unknown when encrypted
  DNS returns, so the dashboard never shows a stale "down" for a path nothing uses.
  A single provider failing on its own keeps its normal, growing backoff. While every
  _encrypted_ upstream is Down but plain fallback works, their retries are capped at
  `outageProbeMs` too, so the LAN leaves plaintext DNS soon after one comes back.
- **Slow authoritative servers** (audit 2026-11): a page embedding many names on a
  domain whose nameservers take > 2.5 s used to make every one of those queries hedge
  and time out, each blamed separately, until every encrypted upstream was Down and
  the LAN fell back to plain DNS for minutes. Silence now counts against non-DoH
  upstreams at most once per `hedgeAfterMs`, never if there is evidence of life since
  the query was sent (at the hedge _and_ at the deadline). Abandoned DoH exchanges
  are closed, so ordinary silence initially marks them Degraded. After three consecutive
  silences without evidence of life, an independent encrypted `example.com` A health
  check gets its own 5 s reply window after sending. A failed check or silence while
  Probing marks DoH Down; genuine transport failures also count towards Down.
  Plain fallback remains conditional on all encrypted upstreams being unavailable and
  fallback being enabled. Unsent queries can wait behind a check or try another encrypted
  upstream; hedges do not abandon a pending response to wait behind a check.
  Received valid late replies over authenticated DoT/DoH count, but plain UDP requires
  matching ID and question. A failure while already Down
  (a leftover in-flight query) doesn't extend the backoff: only a failed probe does.
- **Unreachable upstreams** (all found while testing on hardware):
  - The TCP stage of a connect is capped at 1 s (`TlsStream`); the full connect
    budget (3 s) is for the TLS handshake. A blackholed upstream then fails fast
    enough that the same query can still be answered by the next one. If a
    successful handshake has already consumed the deadline, keep the connection
    warm for the next query without sending the expired question.
  - At the deadline an upstream is only counted as failed if it had at least
    `hedgeAfterMs` since the query was sent to it. Otherwise a query that reached a
    healthy upstream late (after a dead one used up its time) would mark it down too.
  - When a connection fails, every query assigned to it is rerouted, including those
    queued behind a busy DoH connection, so they don't each reconnect to it.
  - `dns_up` feeds the watchdog after every `submit()`: each may block up to
    `maxBlockingMs`, and a queue of them used to exceed the 5 s watchdog.

### 7.2 Health state machine (per upstream)

```mermaid
stateDiagram-v2
    [*] --> Unknown
    Unknown --> Up: answer ok
    Unknown --> Degraded: failure (connect, send, timeout, malformed)
    Up --> Degraded: failure
    Degraded --> Up: answer ok
    Degraded --> Down: 3 consecutive failures
    Down --> Probing: picked after backoff (1s, 2s, 4s ... max 5 min, ±20% jitter)
    Probing --> Up: probe answer ok
    Probing --> Down: probe fails (backoff doubles)
```

Connection setup (TCP + TLS handshake) belongs to the transport; a failed connect is
reported to the health machine as an ordinary failure.

The chain always uses the **first** upstream in priority order that is `Up`,
`Degraded`, or `Unknown`. A `Down` upstream is retried only by a probe (the next real
client query after its backoff), so recovery to the preferred upstream happens
automatically. This is a circuit-breaker with exponential backoff.

A standby upstream gets client queries only when the ones before it fail, so after a
short outage its `Down`/`Degraded` state can stay on the dashboard for days. `retryDue` in `/api/stats`
is true once the backoff is over: the state is only the last result, and the next query that needs the
upstream tries it. With plain fallback on this is usual after an outage of a minute or two, as the others are only
reset if the plain upstreams were Down too. Such an upstream is Down again after one failure, not three. The
**upstream test** (dashboard _Settings → DNS provider → Connections → Test all_, `POST /api/upstreams/test`,
`Forwarder::startProbe`) checks them on demand: `dns_up` sends one `example.com` A
query to each upstream in chain order, one at a time, in a slot reserved for it, so
it never takes a client's. It ignores health and the plain-fallback rule, never
hedges or reroutes, allows `probeTimeoutMs` (5 s) each and stays within
`maxTlsConnections`. A test isn't traffic: a reply puts a `Down`/`Degraded`
encrypted upstream back to `Unknown` (standby, usable again) and changes nothing else
(an `Up` one stays `Up`; OK counts and latency only count client queries). A failure
changes no health state or counter and is only reported (`test` per upstream in
`/api/stats`, `[up] test ...` in the log). Plain upstreams keep their state (§7.3).
The dashboard lists `Unknown` upstreams folded away as standby.

### 7.3 Plain fallback

- If every encrypted upstream is `Down` and `allow_plain_fallback` is on (the
  default, so the internet keeps working), queries go over plain UDP.
- The device logs `[WARN] upstream: ALL encrypted upstreams down — using PLAIN DNS
(visible to ISP)` once per transition, and the dashboard warns on _Home_ and _Settings_.
- Each encrypted upstream keeps probing, and the chain returns to DoT as soon as
  one recovers.
- With the option off (strict privacy), clients get SERVFAIL instead.

### 7.4 Response cache (PSRAM)

- **Key:** lowercase wire qname, qtype, qclass, and the DO bit. The lookup's hash is
  carried in the pending-query slot and reused for an authenticated answer, including
  rewrite targets; cache matches still compare the complete question. Most questions
  are compared directly in the first payload block, with a bounded fallback when
  the question spans blocks. Repeated hits to the LRU head need no list updates.
- **Structure:**
  - a chained hash index over a fixed pool of entries (default 16 384);
  - an intrusive doubly-linked LRU list over the same pool;
  - payloads in a PSRAM slab arena (default 2 MB, 128-byte blocks, chained).
  - 16-bit indices link entries and blocks (up to 65,535 each); default metadata
    occupies 608 KiB.
  - a binary heap of the entries by the time they expire (32 KiB), kept up to date only when an answer
    is stored or removed, never by a lookup.
  - Everything is allocated once at boot, so the hot path does no `malloc`.
- **TTL handling:**
  - We store the insertion time and per-record TTL offsets.
  - On a hit, every record's TTL is rewritten as `ttl - age`. An entry expires when
    its minimum TTL reaches 0. From then on it is a miss, but stays for a day (below).
  - TTLs are clamped to between `min_ttl` (default 0) and `max_ttl` (default
    86 400 s).
- **Negative caching** (RFC 2308): NXDOMAIN and NODATA are cached for
  min(SOA TTL, SOA MINIMUM), capped at 3 h, or 30 s if there is no SOA.
- **Never cached:** SERVFAIL, REFUSED, truncated answers, answers from plain
  fallback, and answers to CD=1 (checking disabled) queries: the upstream didn't
  validate those, so they must not reach clients that rely on its validation.
- **Evicts** expired entries first when the pool or arena is full, the one that expired the longest time ago before
  the others, and only then the least-recently-used fresh one. So an old answer never costs a fresh one its place.
  At most 8 for one answer (`kMaxEvictions`), as the DNS tasks wait for the lock: one of more than 1 KB may not be stored
  the first time into a full cache. What was freed for it stays free for the next try, and the old answer stays until then.
- Holds what the upstreams said, never a decision about it (§5.13), so a changed rule needs no flush.
- Flushed when upstreams change, and from the dashboard.

**Old answers during an outage** (RFC 8767; setting `stale`, on by default, applied live). If no upstream answers,
the client gets the last known answer instead of SERVFAIL, up to 24 h after it expired (`maxStaleSec`), with a TTL of
30 s on every record. `test/test_stale` puts the real parts together and lets providers go away and come back.

- **When:** where SERVFAIL would be sent: after all tries (`Failure::kNoAnswer`), and if there is no room for a lookup.
  Or at once, during an outage (`OutageGate::onMiss()`). A fresh answer always wins: the cache is looked at first, and
  `lookupStale()` gives a fresh one if another lookup has brought it meanwhile.
- **What an outage is** (`upstream::OutageDetector`, fed by the forwarder). The states of §7.2 come too late: 40 s to
  4 min with the whole chain, in the model of `test/test_stale` with the real times. So, since the last reply of any
  upstream, a lookup has failed and
  - connects to two upstreams have failed, a second or more apart (to one, if there is only one), or
  - two DoT upstreams were silent, and so was the next one that we asked for `example.com`. Silence alone may be the fault
    of the names: their own servers can be dead. Or
  - every upstream that a query may use is Down or Probing.

  In the same model this takes 1 to 4.5 s from the first lookup. It ends with the first valid reply. A finished TLS
  handshake isn't one: a broken provider or a captive portal may take connections and never answer. It also ends 30 s after
  the last failure: otherwise an outage at night would still decide about the first lookup in the morning.
  Accepted: if providers take connections and never answer, and there is only a lookup every 12 s or so, each handshake clears
  the evidence. Then every lookup gets its old answer after all tries (2.5 s), not at once.

  **While plain DNS is in use** failed connects to the encrypted ones say nothing. So it is no outage while a plain upstream
  works (`plainWorks()`): one has answered since, and not two checks in a row got no reply. Then only plain ones are checked,
  only while an outage is suspected, and a reply also takes back a Down that dead names caused. Before, one dead name opened the
  gate again and again. If plain DNS doesn't answer either, encrypted and plain ones are checked in turn. Nothing is asked over
  plain DNS before lookups use it.

- **The outage doesn't last longer for it.** After a reply at once the same lookup still goes upstream, as it would
  without old answers: the same slot, the same share of the client (`Pending::answered`), only nothing is sent. Over TCP it
  doesn't count for its connection, which would read no further; at most 8 of them are on their way, more aren't sent on. So the
  forwarder sees the same lookups either way. One at a time was wrong: a name whose own server is dead took the
  only turn again and again, and everybody stayed on old answers. Besides, while lookups come in, the
  forwarder asks one upstream in turn for `example.com` if no connect has failed for 3 s (`outageCheckMs`), whatever its backoff.
  The lookup that finds the internet again is answered from memory, the ones after it fresh. In the model the outage ends
  at most 4 s later than without old answers (a check that has just begun to fail, and the time to the next), mostly earlier.
- **An upstream that answers was reached**, whatever it says. SERVFAIL and REFUSED go to the client as they are:
  SERVFAIL is also what a validating resolver says when DNSSEC fails for a name, and an old answer would hide that.
  RFC 8767 §6 allows both. They don't remove the old answer, so that it is there if the next lookup gets no reply at all.
  An answer over 4 KB stays SERVFAIL too. NOERROR and NXDOMAIN replace the old answer, also with TTL 0, which isn't stored.
- **The rules of now decide:** the policy before the cache, and the answer check (§5.13) for every old answer, so a name that
  was blocked since then, or leads to one, stays blocked. A profile's TTL limit holds.
- **AD is never set**, as the signatures may have expired since. Answers with and without DO stay apart: a client that asks with
  DO gets no answer that lacks the signatures. NXDOMAIN and NODATA are used like other answers.
- **Extended DNS Error** for clients with EDNS: 3 (Stale Answer), or 19 (Stale NXDOMAIN Answer) for an NXDOMAIN (RFC 8914).
- **Time** is monotonic, so setting the clock changes nothing. A restart empties the cache.
- **Shown** as `cached` or `rewritten` with `"by":"stale"` in the query log, as `dns.stale` in `/api/stats` (also in
  `dns.cacheHits`, or in `dns.forwarded` if it was tried first) and as `adblock_dns_stale_total`. `cacheEntries` counts expired answers too.

---

## 8. Configuration

- **`config::AppConfig`** (`lib/core/config`, validated field by field with
  `setField()` and as a whole with `validate()`): upstream providers and the custom
  DoT server, DoH and plain fallbacks, padding, AD pass-through, blocked TTL, local
  answer toggles, the answer checks (`cname`, `rebind`, §5.13), finding names of devices (`find_names`, §5.9), old answers during an outage (`stale`, §7.4), time zone (POSIX TZ, default `UTC0`), log level, and the reboot
  schedule (`rb_mode`, `rb_day`, `rb_time`), and the query log's privacy level (`qlog`,
  §4.4), the pause with BOOT and the status light (`btn_pause`, `led`, `led_pin`, §8.6),
  and the fixed CPU speed (`cpu_mhz`: 240 MHz by default, or 160 MHz, applied at restart). The blocklist URL, update time and source (`bl_src`, §6.3) belong to
  `BlocklistManager` (own NVS keys); rules and bans live in LittleFS files.
- **Storage:** NVS through `IKeyValueStore`, one key per field plus `cfg_ver`
  (schema version; firmware never loads settings written by a newer schema). A
  pair of providers that can't be, as a power cut during a save leaves behind, is repaired
  at the next start, and nothing else is reset. An impossible static IP means DHCP. New keys
  are additive: older settings load with defaults for them.
- **Dashboard updates:** `POST /api/config` takes form fields named like the NVS keys.
  The batch is validated, saved, and applied live (time zone, log level, reboot
  schedule, query log level, answer checks); upstream, hostname and CPU speed changes restart the device (`requiresRestart()`).
  A refused value is answered with a sentence for the owner (`config::fieldError()`), not with the key.
- **`secrets.h`** (gitignored; `secrets.example.h` is committed) only provides
  first-boot defaults: optional Wi-Fi credentials, the initial dashboard password and
  the OTA password. Values set on the dashboard override them.
- **Rules, bans, device names and rewrites** (`/custom.txt`, `/allow.txt`, `/allow_until.txt`,
  `/banned.txt`, `/devices.txt`, `/rewrites.txt`) are written by `util::SafeFile`: write `<file>.new`, close it, read it
  back and compare (resting in between, §4.2), rename `<file>` to `<file>.old`, rename `.new` to `<file>`, delete
  `.old`. A load uses `<file>`, else `.old`, never `.new`, so a power cut at any step
  leaves the old or the new content, never a truncated file. `/found.txt` (§5.9) is written in the same way. (Older firmware only knows
  `<file>`, which is missing just between the two renames.) A rule or ban change is saved
  first and applied second, so a failed save has nothing to undo. For rules, the new list and
  its hashes are built before the save, so a lack of memory also leaves everything as it was
  (507 "not saved: not enough free memory"). A rule list that was not read completely is
  marked on its card and in `/api/health` (`rules_incomplete`). A load that can't read
  the file to its end (bytes read against the file size, or no memory) is logged; the whole
  lines that were read apply, and the file is left alone: each edit reads it again first and
  is refused (507 "not saved: … can't be read") while that fails. Only a settings import,
  which replaces the whole list, may overwrite it. A file counts as missing only if `stat()`
  says so (`IFileSystem::exists()`; without a mounted file system nothing counts as missing), and `.old` is deleted only once `<file>` was read.
  An import over a file that can't be read, with an `.old` beside it, uses another order,
  because that `.old` may be the only readable copy: write and verify `.new`, delete
  `<file>`, rename `.new` to `<file>`, delete `.old`. If it is cut short after `<file>` was
  deleted, the next load uses `.old`. That can be older than `<file>` was: it is a leftover
  that an earlier save could not delete, and `<file>` may only have been impossible to open.
  Changes and their saves are serialised by `BlocklistManager::rulesLock_` and
  `fileLock_` in `ClientTable` and `RewriteManager` (each a `LongLock`, §4.2); the mutexes
  the DNS tasks take are never held during a write.

### 8.1 Settings file (export / import)

`lib/core/config/backup.{h,cpp}` with a small JSON reader/writer (`util/json`). A file
(abridged: `settings` holds every `config::kKeys` entry; the device hostname is
metadata only and never imported):

```json
{
  "format": "esp32-s3-adblock-settings",
  "version": 1,
  "firmware": "0.4.0",
  "hostname": "s3adblock",
  "exported": "2026-11-07 14:02",
  "settings": { "up_pri": "cloudflare", "pad": true, "blk_ttl": 10, "rb_mode": "weekly" },
  "blocklist": { "url": "", "time": "02:00" },
  "rules": {
    "block": ["ads.example.com"],
    "allow": [],
    "blockPatterns": ["ads*.example.net"]
  },
  "bans": ["192.168.1.50"],
  "bansByMac": [{ "mac": "aa:bb:cc:dd:ee:ff", "ip": "192.168.1.50", "madeFor": "192.168.1.23" }],
  "devices": [{ "mac": "aa:bb:cc:dd:ee:ff", "ip": "192.168.1.50", "name": "Dana's phone", "type": "phone" }],
  "rewrites": [{ "name": "nas.home", "answer": "192.168.1.20" }],
  "profiles": [{ "name": "Kids", "safeSearch": true, "services": ["tiktok"], "devices": [] }]
}
```

- **Export** (`GET /api/settings/export`, logged in): while a rule list or the
  bans can't be read it is refused (507 `not exported: the allow rules …`), and without
  memory for a list with `not exported: not enough free memory …`. Rewrites, device
  names and profiles that can't be read don't stop it: the file has no such section then, so an import leaves
  them alone, and the reply says so (`X-Not-Exported: rewrites, device names, profiles`, shown by the page).
  `bans` has the last known addresses, all that v0.10.0 imports, and `bansByMac` the rest (in any order;
  a MAC in `bans` works too). In both lists `ip` is the last known
  address and `madeFor` the one the entry was made for, if another; `"shared": true` as in §5.9. Bans for
  0.x and 127.x, which v0.10.0 took, are left out and counted as ignored. `url` is empty
  for the built-in list, so a later default change still applies. An uploaded list isn't
  in it, nor that there is one. Never includes passwords, Wi-Fi credentials, rewrites
  and allow rules with an end, statistics or the query log. Permanent aliases that loop
  without a timed or removed rewrite are refused (409, with the name): that file couldn't be
  imported.
- **Import** (`POST /api/settings/import`, multipart, logged in + CSRF checks): the
  upload goes into one PSRAM buffer sized from Content-Length (at most 640 KB:
  2 × 1000 rules of 253 characters), then `parseBackup()` validates the **whole** file
  before anything is applied. Settings go through the same `setField()`/`validate()` as
  the form (starting from the current values, so a file with a few keys changes only
  those); rule domains use the same normal form as the dashboard
  (`rules/rule_domain`), duplicates collapse (found with a hash table: comparing each rule
  with all before it read ~127 MB per full list); bans must be IPv4 or MAC addresses;
  rewrites pass the checks of the form (loops once all are read, as the order doesn't matter,
  and at most 64). If the lists don't fit
  in PSRAM next to the file, nothing changes (507). A file with both lists doesn't need the old
  ones: after a start without the custom rules (§4.3) they are not loaded, so an import also
  works when they are too large for that (`RuleStore::replaceBoth()`). It saves the block rules,
  then the allow rules, and applies both at once. If the second save fails, the old allow rules
  stay on flash and apply with the new block rules, or, if they can't be loaded, no rule does
  and the cards say so. After a power loss between the two saves the board starts with the new
  block rules and the old allow rules. The log says how long receiving, checking and applying took. The first problem is
  reported with its path (`rules.block: invalid domain "…"`). A known section, or `url` or `time` in
  `blocklist`, that is there twice is refused too: the page reads the list address with `JSON.parse`, where
  the last one wins, and asks before it sends the file. Both must see the same address.
- **Measured** with 2 × 1000 long rules: an import takes 11 to 13 s, with DNS answers up to 155
  to 197 ms meanwhile and none lost; an export (429 KB) takes 1.6 s, right after a restart 2.6
  to 2.8 s. About 144 KB of internal heap stay free.
- **Semantics:** a section present replaces that part (rules, bans, device names and permanent
  rewrites as whole lists);
  a missing section leaves it unchanged. Allow rules with an end (§6.1) are in no section:
  running ones survive an import and override an imported block rule until they end, unless
  the file allows the same name for good. Timed rewrites are kept in the same way, but for those
  that the file replaces (the same name and kind of answer, or an address against an alias), whose
  alias would loop with it (`*.lan.home` → `nas.lan.home` in the file, `nas.lan.home` → `x.lan.home`
  timed), or that no longer fit into the 64; the reply says how many ended. `/rewrites.txt` that
  can't be read refuses edits (`"rewrites":{"incomplete":true}` in `/api/stats`) until an import
  with a `rewrites` section replaces it (`RewriteStore::replacePermanent()`) or
  `POST /api/rewrites/reset` does with what could be read of it, after one more try
  (`startAgain()`; 409 if the file was read completely). A file that can't be opened counts as
  damaged there, whatever the cause (as in §6.1), so a restart comes first. Only a lack of memory
  doesn't count. Both lose the timed rewrites that couldn't be read. `format` and `version` are required; a higher
  `version` is refused (newer firmware), unknown keys are skipped and counted, so a
  file from newer firmware with only new keys still imports.
- **Patterns** (§6.1) are in `rules.blockPatterns` and `rules.allowPatterns`, which 1.0.0 skips. They are there only if there are patterns. Each belongs to
  its list: a file with the patterns alone is refused, and one with the list alone removes the patterns. A second
  blocker (§8.7) gets them in the same way; one with 1.0.0 then takes no copy at all and says `newer_main`, as for
  every key that it doesn't know.
- **Profiles** (§5.11) are one more list: present, it replaces all of them. Pauses are in no file, and
  a profile that is paused stays so if the file has one of its name, or one with another name and one of its devices. Firmware that doesn't know the
  key skips it. A service that this firmware doesn't know is skipped and counted. The answer names a
  hardware address that several devices share now (a repeater), as nobody can tell which one is meant.
- **Parser limits** (hostile input): strict RFC 8259 syntax, nesting depth 16,
  unsigned integers only, strings longer than their field are errors (never
  truncated), `\u0000` and lone surrogates rejected, values decoded before validation.
- **Apply order:** settings are saved to NVS first; if that fails nothing else changes.
  Then blocklist URL/time, rules, bans, device names, rewrites, profiles. A rule list, the bans, the device names, the rewrites or the profiles that can't be saved stay
  as they were and the reply names them (`not saved: … (3 allow rules); imported …`; 507 if
  nothing at all was imported, else 200). An upstream change restarts the device.

### 8.2 Scheduled reboot

`lib/core/sched/reboot_schedule.{h,cpp}`, checked every 2 s from `loop()`:

| Rule                     | Why                                                                                                                           |
| ------------------------ | ----------------------------------------------------------------------------------------------------------------------------- |
| Clock synced, year valid | no reboot at a time nobody chose                                                                                              |
| 60-minute window         | a board busy with an upload (firmware, list, settings), a new image on trial or a DST gap still gets it; no catch-up later on |
| Started < 10 min before  | it has just restarted: skip the day (also stops a loop if NVS can't be written)                                               |
| `rb_last` = slot date    | saved before restarting: never twice for one day, also across DST's repeated hour                                             |

The date recorded is the slot's own day, so a 23:30 slot that fires at 00:10 belongs
to the day before. The restart reason (`scheduled reboot (weekly, Sun 04:00)`) is kept
in RTC memory like every deliberate restart.

---

### 8.3 Static IP

`config::StaticIp` in `AppConfig` (`ip_mode` dhcp|static, `ip_addr`, `ip_mask`, `ip_gw`; DHCP
by default), applied with `WiFi.config()` before the join. The board's own resolver stays
127.0.0.1. Like the hostname it is neither exported nor imported: a restored backup must not
put two boards on one address. A stored address that no longer validates means DHCP; the
other settings are kept.

- **Checks before saving** (`checkStaticIp()`): private address, contiguous mask from /8 to
  /30, gateway in the same subnet, no network or broadcast address. Then an ARP probe
  (`platform::addressAnswers()`, up to 1 s in the web task) refuses an address another
  device answers for, and a new gateway nothing answers for: logging in from the LAN works
  without a gateway, so the trial alone would keep a wrong one. It can't see a device that is
  switched off, or another subnet. Refused while new firmware is being verified (a restart
  would roll it back).
- **Trial** (`StaticIpTrial`, NVS key `ip_trial`): the first boot with a new address records
  the attempt before using it. The marker names the address, so a failed change to
  another address leaves the confirmed one alone. A dashboard login there keeps the address; 10 minutes on
  Wi-Fi without one, or any restart, goes back to DHCP. If the attempt can't be recorded,
  the board uses DHCP.
- **Later lockout** (a new router with another subnet): holding BOOT for 10 to 30 s while the
  firmware runs, the wait for Wi-Fi and the setup pages included, then letting go clears the Wi-Fi credentials,
  the static IP and the dashboard password (`util::ButtonHold`; next section). It acts on release and ignores longer holds because
  the USB bridge's DTR signal drives the same pin. Holding BOOT _during_ a reset starts the
  chip's flashing mode, not the firmware.

### 8.4 Reset with the BOOT button

One gesture for every way of being locked out: the Wi-Fi details, a static IP, the dashboard
password, the read-only key and the pause key go, everything else stays (`portal/reset.*`). There is no second gesture for the
password alone: nobody could see which of the two the board took. "Forget Wi-Fi" on the
dashboard keeps the password. The board answers DNS until the button is let go, then restarts,
which also ends every login session and lockout (both are only in RAM). While a new
firmware is on trial (§9), the reset waits until it has passed, as a restart would undo the update; after 10 minutes it is
forgotten (`diag::WaitingReset`). Before the Wi-Fi is up (`resetIfBootHeld()`) a new image erases nothing and
only restarts: that goes back to the previous version, whose setup may be a worse one.

Order of the writes, so that no cut and no failed write leaves the setup network open while the
old password still counts:

1. **Marks**: `reset_begun`, a reset has begun, and for which password (the first 4 bytes of its
   random salt), and `setup_press`, see below. Without the first one nothing happens.
2. **Read-only key and pause key, then password.** The keys go first: whoever has to choose a new password must not
   leave an old key behind that nobody thinks of. Each is overwritten, then erased: after a failed erase NVS says "missing" until the next
   start, so only a write proves it. If that fails, the marks go too, a line in the log says so,
   and nothing else changes.
3. **Static IP and Wi-Fi details.** If power goes before this, the board may only be on the old
   Wi-Fi without a password, where nobody can choose one without the code from the serial
   console.
4. **`reset_begun` removed.** While it is there, every start repeats steps 2 to 4 before it reads the
   settings or the password (`web::finishReset()`).

A mark that stays behind (a flash fault, or a rollback to firmware that doesn't know it) must not
remove a password chosen later: it names another one and is dropped. Saving new Wi-Fi details
drops it as well.

**The setup after a reset ends with a short press of BOOT** (50 ms to 3 s, `setup_press`,
`portal::needsPress()`). The board still holds the owner's rules and names, and whoever finishes
the setup is its admin; somebody nearby can fill in the pages, but not press the button. Not at a
first start, when there is nothing to protect, and not after "Forget Wi-Fi", which keeps the password.
Installing over USB without "Erase device" also removes the password but keeps rules, bans, device
names and rewrites, and that setup needs no press: it takes a cable, and the installer offers to erase.

- The checked details wait in RAM, for 2 minutes. Nothing is written before the press. The page
  shows the Wi-Fi name and asks the board again every 3 s (`/wait`, a refresh without a script).
- One setup waits at a time. Any form that comes in meanwhile switches the button off until the
  time is up, even with the right token: anyone can read that from the air. So a press never
  confirms details other than the ones on the board's own page. The same form sent twice is not a
  second setup, and opening a page isn't either (phones do that by themselves). Step 1 sent again
  always gets the "busy" page, whether the Wi-Fi password was right or not. Only the button tells:
  it goes off after a wrong one. So a stranger who reads the token from the air can check one
  guess per wait, fewer than 30 an hour; the same network carried the password itself in clear.
- After a wait that ended, and after a press that didn't count, no new wait starts for 10 s: the page
  that said "press" has refreshed by then.
- The press is needed until the board has joined (`portal::setupDone()`), so also after a restart
  or a wrong Wi-Fi password.

**Values in `src/secrets.h`** count again, as at the first start. A real `WEB_PASS` is then the
password, so whoever changed it because others know it must change it again. With a placeholder or
weak one, a board with Wi-Fi in `secrets.h` rejoins that Wi-Fi without a setup page and needs the
one-time code from the serial console. ArduinoOTA only knows `OTA_PASS`, never the dashboard
password; the reset doesn't change it.

### 8.5 Storage that can't be mounted

`diag::openStorage()` (`lib/core/diag/storage.*`), once per boot, after NVS and before anything
reads a file. Up to v0.10.0 `LittleFS.begin(true)` formatted after any failed mount, which erased
rules, bans, rewrites and hourly totals without a word. Now the partition is mounted without that,
three times with 300 ms in between. If all fail, it is formatted only when:

- **it was never used**: the first 64 KB are all 0xFF (LittleFS always has a superblock in the first
  8 KB). That is the first start after flashing an erased board. Anything else there, also
  another project's data, may be the owner's;
- or **the owner asked for it**: `POST /api/storage/reset` (login, CSRF header; 409 while the storage
  works) stores the permission and restarts. The next start tries to mount first: if that works,
  everything is back and nothing is erased.

The permission is one number in NVS (`fs_format`). It is written before the format, for the first
start too, and set back to 0 after it: a power cut in between leaves half a file system, and the
next start formats again instead of asking. It is used once, also if the format fails (`broken`),
and a mount that works takes it back.

Until then the blocker answers DNS without lists. `/api/health` lists `storage_unreadable`,
`/api/stats` has `"storage":"unreadable"`. Files are never written, as nothing is mounted: edits
of rules, bans and rewrites are refused, and so are uploads and "Update now" (507). A settings export or
import is refused as a whole (507): the file would lack all lists, or only the settings would be restored.
Profiles (§5.11) count as incomplete, not as empty: no limits are in effect, `profiles_incomplete` is
listed too (as `rules_incomplete`, `bans_incomplete` and `rewrites_incomplete`), and every change, `POST /api/profiles/reset` included, is refused (507).
`BlocklistManager::begin()` doesn't read `bl_src` and `bl_from` then: without a list it would
note "back to the URL" and lose an uploaded list for good, even if the next start can mount.
For the same reason `ListSourceState` changes and saves nothing before its `begin()`, and a different
blocklist URL is refused (507) together with the time sent along with it: it would request a download.
The same URL and the time alone can be saved.

Firmware up to v0.10.0 still formats, also after a rollback to it.

### 8.6 Short press of BOOT, status light

Both are off by default, apply without a restart and are part of the settings file.

**A short press pauses ad blocking** for 5 minutes, another one ends any pause (`btn_pause`,
`util::PauseButton`). It is the pause of the dashboard (`ClientTable::pause()`): the blocklist and the
owner's block rules rest, profiles, bans and rewrites go on. Only `loop()` looks for it, so the setup, where
a short press confirms (§8.4), never takes one for a pause. GPIO 0 is no plain button (serial tools
pull it through DTR), therefore a press counts only if

- the line was low for 50 ms to 1.5 s. It is decided after the release, so a 10 s hold never pauses first;
- it was high for 2 s before and stays high for 0.5 s after it: pulses in a row do nothing, a double
  press neither;
- it began at least 10 s after `loop()` started, or after the setting was turned on;
- nobody missed a part of it: with more than 0.5 s between two looks it is forgotten. So during a
  blocklist download, which `loop()` waits for, presses do nothing.

At most 6 pauses start this way in 10 minutes; ending one is always possible. A tool that holds DTR for
half a second after seconds of rest can't be told from a finger.

**The light** (`led`: `off`, `problems`, `always`; `diag::StatusLight`) differs by rhythm, not only by
colour: steady green = working, 2 s on and 2 s off in yellow = paused, 0.5 s on
and 0.5 s off in red = problem. A problem is only what stops the blocker's work (`diag::LightFacts`): no
Wi-Fi, port 53 closed, every DNS provider down, no blocklist, storage unreadable. It has to last 10 s.
Mode `problems` stays dark while blocking is paused. No colour is brighter than 5 %.

- `led_pin` is 48 (DevKitC-1) or 38 (its version 1.1). Nothing else is accepted: GPIO 35 to 37 are the
  PSRAM's. While the light is off the pin isn't touched.
- The Wi-Fi supervisor drives it every 500 ms, before that the wait for the Wi-Fi and the setup pages. The
  DNS tasks have nothing to do with it. RMT sends the 24 bits by itself in 30 µs, only when the colour
  changes, and the wait for it ends after 10 ms (the core's `rgbLedWrite()` would wait forever). A write
  that came late (a flash write holds up the interrupt) is repeated. After 3 failures in a row
  `diag::LightDriver` waits a minute, sets the RMT channel up again (one that lost its "done" refuses every write) and tries again; the log says so once. Switched off or moved
  to the other pin, the light first gets dark, however long that takes, and only then the pin is released.
- The LED keeps its colour while it has power, also over a restart. So the first look after a start always
  writes. Firmware that doesn't know the light (up to v0.10.0) leaves it as it was until the board is unplugged.

### 8.7 A second blocker that follows the first

Two boards in one home, so that DNS survives a restart of one, should block the same. One is the
**main** board, the other **follows** it: every 5 minutes it asks for the main board's settings file
(§8.1) and takes over what differs. One direction only. The logic is in `lib/core/follow/`; the
routes and this board's lists are in `src/web/dashboard_follow.cpp`, the connection in `platform/lan_link.*`, the
cipher in `platform/aes_gcm.h`.

**Roles.** A board with a key is a main board and only answers; one with an address and a key follows
and only asks. `follow::Service` refuses each while the other is there, so there are no chains and no
circles. Several boards may follow one main board with the same key.

**What is copied** (`follow/copy.cpp`): custom rules, bans, device names, permanent rewrites, profiles,
the blocklist's address and the settings in `kCopied`: DNS provider, privacy, time zone, scheduled
reboot, help page, old answers (`stale`), finding names (`find_names`: off is meant for the home, not for one board). **Never:** names that were found, Wi-Fi, passwords, keys, hostname, static IP, log detail, CPU speed (`cpu_mhz`), pauses, rules and
rewrites with an end, help requests, the query log, counts, the follow settings themselves, and an
uploaded list file (the reply says that there is one, `mainUploaded`). A new settings key must go into
`kCopied` or `kOwn`: until then `test_follow` fails, and a main board doesn't send it. One that is copied and that
firmware 1.0.0 doesn't know also goes into `kLater`. It is only in a copy while it isn't at its default, or every follower with
an older firmware would refuse the whole copy (`newer_main`, below), and a copy without it means the default.

**Times are shifted** (`adapt()`), so that the two boards never download, load or restart together: the
daily list and a scheduled reboot run 90 minutes later than on the main board (150 or 210 if one would
meet the other's), past midnight on the next weekday.

**Pairing.** `POST /api/follow/key` on the main board makes 128 random bits, shown once as 28 characters
with 12 check bits. NVS keeps them (`fm_key`) with a mark that is also in the file `/follow.id`: when
the storage was formatted, the mark is gone, and the main board refuses until its owner makes a new key.
Otherwise an empty main board would empty the other one too. The mark also goes when the owner starts a
damaged list again (`rewrites/reset`, `bans/reset`, `devices/reset`, `profiles/reset`;
`Service::startAgain()`, before the list is written): what could be read of it then counts as complete,
and the second blocker may have the last good copy. Both boards say: export the settings on the second one
first, then make a new key. `POST /api/follow/start` on the second board
takes address and key; both are stored (`ff_addr`, `ff_key`) with the first answer that opens, and until
then nothing is locked or changed.

**One question** is `POST /api/follow/pull` on port 80, without a login. Both messages are sealed with
AES-256-GCM, with one key per direction (HMAC-SHA256 of the pairing key) and random nonces
(`follow/wire.h`):

- The request has a random challenge, the revision that the follower has, and the main board's token and
  counter. The token is new with each start of the main board and the counter only rises, so a
  replayed request costs one small decryption, and gets a short greeting instead of a copy.
- The reply authenticates that challenge: a recorded or swapped one doesn't open. It says _unchanged_,
  _data_ (the settings file), or _refused_ with a reason: storage or a list can't be read completely, the
  storage was started again, no memory, an alias that loops, or asked again within 5 s of a copy.
- The revision is the SHA-256 of the file. The main board remembers it until a request with a login has
  changed something (`Dashboard::check()`, one place for all routes; not for what only reads, like
  `/metrics`) or an hour is over.
- A wrong key, no key and a damaged request get the same 403; after five of them from one address 429, for
  30 s to 5 minutes. That count is not the one of the dashboard login. Every request is opened first (fixed
  length, one small decryption), and one that opens is always answered: rubbish from the follower's own
  address or from many others can't lock it out. Only a fresh request clears the count, a recording doesn't.

HTTP codes and a missing answer are not authenticated. They change the text on the follower, never data.

**Taking a copy over.** `Follower::poll()` runs in the maintenance task: one socket, no step begins after
30 s (one takes up to 2 s), the result in PSRAM. Meanwhile nobody looks at the BOOT button, so it doesn't begin
while that is down; a press that begins during those seconds can be missed. `Follower::tick()` runs in the web task between two requests, like every other edit. It
checks the whole file, compares each part with what the board has, and saves only what differs: no
flash write while nothing changes. Learned addresses don't count as a difference. It keeps what it has and says why if:

- the file has entries that this firmware doesn't know and the main board runs another version
  (`newer_main`);
- the main board has no entries at all, this one does, and this pairing has not brought a good copy yet
  (`main_empty`, `ff_proven`): then the new, empty board was probably made the main one by mistake. The owner
  can say _copy anyway_ (`POST /api/follow/now` with `empty=1`). Later an empty main board is copied: if
  its lists got lost by accident they are incomplete, or the mark in `/follow.id` is gone. Accepted: a
  list file that vanishes without a trace can't be told apart from an emptied list, and is copied as one;
- a setting needs a restart, but new firmware is still on trial here or the main board started less than
  10 minutes ago. This is asked before the first part is saved.

A restart comes after all parts are saved, and never twice for the same settings (`ff_restart`): an NVS
that forgets them would restart the board for ever. The revision is only in RAM, so the first copy after
each start is complete and compared again: a power cut in the middle repairs itself. It is forgotten before
the first part is saved, too, so half a copy never counts as one that the main board had. When something can't be
saved, the pause between attempts doubles up to 4 hours, and while the main board is busy from 30 s up to 5 minutes.

**Pauses of profiles** aren't copied, in either direction: to take a child offline, pause the profile on both boards.
A profile that is paused here stays so when a copy brings it with another name, if it still has one of its
devices (`ProfileStore::replaceAll()`, also for an import). With a new name and all devices changed at once the pause ends.

**On the follower** what is copied can't be edited: 409 with `follow::kLocked`. A test sorts every route that
changes something into locked or free. Free are pauses, timed allow rules and rewrites, list and firmware
uploads, and the board's own settings. Stopping keeps everything that was copied. A BOOT reset (§8.4)
keeps the pairing on both sides, so a board that is given away must stop following or drop its key first.
Without a good copy for 24 hours `/api/health` lists `follow_stale`; blocking goes on.

| Route                       | Access | Does                                                                        |
| --------------------------- | ------ | --------------------------------------------------------------------------- |
| `GET /api/follow`           | login  | role, last question of a follower, state of the copy                        |
| `POST …/key`                | login  | makes a key (`{"key":"…"}`, never shown again); the old one stops working   |
| `POST …/key/remove`         | login  | withdraws it                                                                |
| `POST …/start`              | login  | `address`, `key`: asks the main board for the first time                    |
| `POST …/stop`, `POST …/now` | login  | stops following; asks now (`empty=1`: also takes a copy without entries)    |
| `POST …/pull`               | key    | the sealed request of a follower, at most 1 KB, only from private addresses |

`role` is also in `/api/stats` (`"follow"`). An address must be a private IPv4 address or a `.local` name
that leads to one; the port is always 80, and redirects aren't followed.

**Tests.** `test/test_follow` has two boards in one process with the real stores of `lib/core`.
`tools/sim_board/` is a second blocker as a program for the computer: the same `lib/core` code,
real sockets and files, and a small software AES-GCM checked against the NIST vectors.
`tools/test_sim_board.py` runs two of them against each other (also in CI), with changed and replayed answers and power
cuts; `tools/follow_board.py` runs one against a real board, in both roles.

## 9. Security model

**Threats considered:**

- Another device on the LAN calling the API.
- A web page the admin visits making cross-site requests (CSRF).
- An on-path attacker on the internet side tampering with blocklist or upstream
  traffic.
- A malicious firmware upload.

**Accepted:**

- An attacker who can sniff the LAN can read the login password and session cookie
  (the dashboard is plain HTTP).
- The setup access point is open during provisioning: someone in radio range could sniff
  the Wi-Fi and dashboard passwords typed there, or claim an unclaimed board first (the
  owner notices: the board isn't on their network, or their password doesn't work, and an
  erase starts over). The window closes when a board with a
  password has joined Wi-Fi.
- A LAN client that deliberately trickles a request body (a byte every few seconds)
  holds the single web task: the dashboard is unavailable meanwhile (DNS is not
  affected), and after 10 min the software watchdog restarts the board (not while a new
  image is on trial: that would undo the update). Every
  accidental slow-client case is bounded by seconds (§4.3). File uploads are different:
  each 1436-byte chunk of a logged-in client's upload counts as progress. An upload
  (blocklist, firmware, settings) gets 5 minutes in total (`util::UploadLimit`, §6.3).
- `GET /api/health` tells any LAN host the firmware version and build commit and
  coarse health (e.g. that DNS is on plain fallback or the list is stale, query
  totals). The version helps an
  attacker match known bugs; that is the price of a monitor without the password.
- The software watchdog runs in the `esp_timer` task. If that task died while the
  blocklist download was stuck in its unwatched phase, nothing would restart the board
  (two independent failures; a dead `esp_timer` also stops Wi-Fi and lwIP timers).
- Open items from the 2026-11 audit, each a decision rather than a quick fix:
  - **Unsigned firmware on request** (W11): anyone with a session (sniffable on plain HTTP) can
    send `allow=unsigned` and install any image. The signature (below) protects against a changed
    download, not against somebody with the password.
  - **Toolchain not hash-checked:** the pioarduino platform and its packages come
    from mutable GitHub release URLs; the SHA-256 in `platformio.ini` is a comment.
  - **Secrets at rest:** NVS holds the Wi-Fi password in plain text and the
    dashboard password as PBKDF2 with 4096 iterations (OWASP suggests far more);
    flash/NVS encryption is off.
  - **Multipart field values** are accumulated by WebServer without a total limit
    (each line ≤ 16 KB, 5 s): closing it needs a patched copy of the library.
  - The blocklist download (`esp_http_client`) doesn't check certificate dates.

**Controls:**

- **Dashboard auth:**
  - The dashboard opens on a login form; only the page shell (`/`, no data) is
    public. `POST /api/login` checks the password and sets a random 128-bit session
    token in an `HttpOnly; SameSite=Strict` cookie (8 slots, least recently used one
    replaced, 30 min idle / 24 h absolute expiry, all revoked on a password change,
    `POST /api/logout` ends one). Every other `/api` route needs that session or Basic
    Auth (for scripts; two also take the read-only key, and `/api/pause` takes the pause key only, below); 401s carry no `WWW-Authenticate`, so browsers never show
    their own login box. Session checks are a 32-byte compare, no PBKDF2.
  - All state-changing endpoints are **POST-only**.
  - The password is stored as a PBKDF2-HMAC-SHA256 hash with a salt in NVS
    (`mbedtls_pkcs5_pbkdf2_hmac`). It is never stored or logged in plain text.
  - Until a password has been chosen (first start, or after a reset with BOOT), a login with the setup code can
    only read and set the password; every other change gets a 403.
  - After 5 failed logins, the client IP is locked out with backoff (30 s doubling to
    5 min). There is deliberately no global lockout (any LAN client could use it to
    lock the owner out). Locked entries are never evicted from the 32-entry table;
    when all are locked, newcomers share one overflow entry. Residual risk: an
    attacker controlling 33+ LAN addresses can lock out clients new to the table.
  - Distributed guessing is throttled without a lockout: every failed login costs a
    fixed 1 s in the single web task (plus PBKDF2), so the total guess rate is about
    1/s regardless of how many addresses are used. Against a 10+ character password
    or the 60-bit setup code that is infeasible; the worst case is a slower dashboard.
  - The Wi-Fi setup page asks for the first password (`PasswordStore::setInitial()`), with
    no setup code: whoever is there chooses the network too. It is allowed only while no
    password is set, or to retype one chosen there before the board has joined
    (`auth_pw_new` in NVS; `lockInitial()` clears it after the first join). A one-time
    token ties that step to the phone that sent the Wi-Fi details; the Wi-Fi password itself
    is refused. "Forget Wi-Fi"
    on a configured board opens the setup page again but never offers a password.
  - **Forgotten password:** only a hold of the BOOT button removes it (§8.4), never a request
    or a serial command. The setup that follows needs a short press of the button, so
    somebody near can't take over the board with what stays on it. What remains: they can keep
    the setup busy (each try costs the owner 2 minutes), and read the new passwords from the air,
    as at any setup (§9.1). Somebody who is there at that moment can also put up a copy of the
    setup network, show the owner a faked "press the button" page and have their own setup waiting
    on the real board; without a display on the board the owner can't see that. Or they switch the button off and keep the web
    server busy, so that the owner's page stands still at "Press the button", and then let their own
    setup wait. That is why the page says not to press when its seconds stand still. **DTR:** a serial program drives the same line. One that holds it
    low for 10 to 30 s and lets go resets the board, one that does so for 50 ms to 3 s while
    a setup waits confirms it; the board can't tell. Usual monitors set DTR and RTS together,
    which leaves the line alone, and flashing tools reset the chip as well. It needs a cable.
  - Without the setup page (Wi-Fi from `secrets.h`), a random one-time setup code printed on the
    serial console is required; a placeholder/weak `secrets.h` password never works.
  - Changing the password checks the current one (or the setup code) through the
    same lockout and 1 s delay as a login, so a stolen session cookie can't be used
    to guess it.
  - Multipart "done" handlers (blocklist, firmware, settings upload) re-check their
    own request (`uploadDoneAllowed()`): the upload callback that checks auth only
    runs for requests carrying a file part, so a flag left by an earlier upload
    must never authorize a later request.
- **Request bodies:** every route is a `BoundedRoute` (`src/web/bounded_route.h`),
  including the catch-all 404. Arduino's WebServer reads a plain POST body into one
  heap buffer sized by the client's Content-Length (`-1` = unlimited) before any
  handler runs, so any LAN host could fill PSRAM. `canRaw()` sees the length once
  the headers are in and answers 413 for anything over 8 KB or negative, before the
  body is read. Known gap: non-file fields of a _multipart_ request are still
  accumulated by the library without a total limit (each line ≤ 16 KB, 5 s);
  closing it needs a patched copy of the library.
- **CSRF:**
  - We keep upstream's custom `X-Requested-With` header check, which a plain
    `<img>` or `<form>` cannot set.
  - We also reject mutating requests whose `Origin` or `Referer` host is not the
    device. This blocks DNS-rebinding attacks that reach the API through an
    attacker's hostname.
  - The `Host` header must be the device IP or `*.local`.
- **Read endpoints** (`/api/stats`, `/api/config`) need a login too (upstream leaves
  them open), so client IPs and MACs are no longer visible to the whole LAN.
  The original full stats response remains available to scripts. The dashboard uses
  `GET /api/stats?view=live` between full refreshes: it omits custom rules (but not
  `rulesState`, whose change triggers a full refresh), the blocklist
  URL and schedule, the update URL, and restart diagnostics. Client
  counters, rewrites, upstream tests and blocklist update status remain live.
  Authenticated clients can also request only the omitted fields with
  `GET /api/stats/settings`.
- **What the dashboard asks for:** one request at a time, never a second one while one
  is on its way. A visible page asks once every 10 s for what is most overdue on the
  open page: live statistics every 30 to 60 s (every 10 s while a blocklist is being downloaded, for up
  to 6 minutes), the full ones and `/api/history` every
  minute, the query log every 20 s on _Activity_ (not while a line is open or the page is
  scrolled down) and once a minute on _Home_, `/api/health` every 1 to 3 minutes. Opening a page and
  an action read what they need at once, coming back to the tab everything that is overdue. A running provider test is followed every
  second. No answer: again after 5, 10, then every 20 s. An error on the long answers
  (mostly 503, no memory): only the short one goes on, and the long ones wait 5 s, twice as
  long each time up to a minute. A version other than the one the page started with makes
  the page load itself again (with unsaved settings it says so instead). A hidden tab reads live statistics once a
  minute (subject to browser throttling). Uploads stop all of it, and so does
  "Is it working?" (§5.10) for its 6 to 8 s; any action ends that check at once. What is sent for a device
  or the list depends on an answer from that moment (`sure()`): without one nothing is sent. Without
  `/api/history` (404, or 503: no memory for the counters) the page leaves the charts out.
- **Dashboard page:** three files without data, so without a login: `/` (gzipped,
  fetched on every visit), its script (`/a-<hash>.js`) and the font (`/f-<hash>.woff2`). How large each may
  get is checked in `tools/test_web_pages.py` (`PAGE_GZ_BUDGET`, `SCRIPT_GZ_BUDGET`, `RAW_BUDGET` and the font's test). The names of the last two change with the content and
  browsers keep them for a year, so an ordinary visit transfers only the first. They
  are loaded one after the other or over at most two connections (§11). The CSP allows
  the two inline scripts by hash and what they load (`'strict-dynamic'`); markup that got
  into the page could not run anything. If the script doesn't arrive (the board is
  busy or has just been updated), the page tries three more times, reloads itself at most
  twice and then waits for the user.
- **A planted script:** a device that had the board's address or name before (or answers in
  its place) could leave its own script under `/a-<hash>.js` in the browser's cache for a
  year, and it would then run with the owner's session. So the page names the script's
  SHA-256 (`integrity`) and asks past the cache (`?` and the time, so that this address can't have been prepared too) when it doesn't match. Chrome checks
  that on plain HTTP too (measured); the standard doesn't limit it to HTTPS. It doesn't help
  while such a device is still answering: then the page itself is theirs.
- **Update from the browser:** the page stops a download that gets longer than `update.json`
  says and compares its SHA-256 before anything goes to the board.
- **After a logout or an expired session** the page forgets statistics, log and devices; a
  logout only counts with a 200 or 401 and then loads the page again.
- **Query log** (§4.4) is browsing history: `GET /api/log` needs a login
  (`Access::kRead`), `POST /api/log/clear` also the CSRF checks. It lives only in RAM:
  never in flash, on the serial console, or in `/api/health`, `/api/stats` or a settings
  export. Names are untrusted and escaped as JSON; the answer is `no-store`. Whoever can
  sniff the dashboard's plain HTTP (accepted above) can read it too: `anon` or `off`
  avoid that.
- **`GET /api/history`** (§4.5) has today's devices and most blocked names: the same rules as
  for the query log, whose level and clearing apply to it. Only its totals of hours and days, numbers
  without names or devices, are on flash; they are in no export.
- **`GET /api/why`** (§5.8) shows which rules and bans apply to a name: it needs a login
  (`Access::kRead`), is `no-store` and never logs the name.
- **`/api/check`** (§5.10) needs a login, and only the address that started a check gets its
  result. The one-time names hold nothing but a random id. Floods of such names are answered
  like any other query, but no counter shows them.
- **Help page** (§5.12): the only routes without a login that change something. `check()` in this order: headers (no-store, CORP
  same-origin, nosniff, no frames), Host, switched on, private address, and for POST the CSRF checks. A
  refusal looks the same to another site whether the page is on or off. Bodies up to 512 bytes. Its
  script has the dashboard's origin, so the dashboard's rules hold: text only, script by hash, `connect-src 'self'`, and
  nothing is read from the page's address.
  **Accepted:** malware on a device can pause the list for that device for 20 minutes an hour (it could also
  use another DNS server); devices behind a second router share a pause; a host with many addresses can
  take the half of the places for unknown devices, 2 hours at a time; the list of shared endings
  that can't be asked for (`co.uk`, `github.io`) is incomplete.
- **Read-only key** (`auth::ReadKey`), for programs that shouldn't hold the password: "ab\_" and 160 random
  bits. None until the owner makes one, shown in that one answer (`POST /api/key/new`, `no-store`) and
  never again. NVS has its SHA-256 only (`read_key`). PBKDF2 would add nothing, as there is nothing to
  guess, and it would cost time on every request.
  - **What it opens:** routes with `Access::kReadKey`, which are `GET /metrics` and `GET /api/summary`
    (§4.6). `RouteAccessTest` fails for a third. Everywhere else `Authorization: Bearer` is no login (401).
    It doesn't count as a login of the owner either, so it can't confirm new firmware or a static IP.
  - **Only as a header,** never in the address, where it would end up in logs and histories.
  - **Wrong keys** lock the address out like wrong passwords, but without the 1 s delay (nobody can
    guess 160 random bits, and it would only let any LAN host hold up the web task) and in a `LoginGuard` of
    the key itself (`auth::RandomKey::check()`, the whole decision): an old key in Home Assistant must not lock the owner out on the same
    computer, and a right key must not reset the count of wrong passwords. The right key works during a
    lockout, so that a corrected one works at once.
  - **It goes** with "remove", with a new key, with the BOOT reset (§8.4) and with an installation that erases NVS. It stays
    with an update, a changed password and "Forget Wi-Fi". It is in no export. Firmware 0.10.0 ignores it.
  - **Accepted:** it crosses the LAN in clear, like the password. Whoever reads it there learns totals, among them
    how much is looked up at what time, so roughly when somebody is at home.
- **Pause key** (`auth::PauseKey`, NVS `pause_key`, "ap\_"), for a switch in Home Assistant. Made, stored, shown once, compared,
  replaced, removed and erased by the same code as the read-only key (`auth::RandomKey`, `POST /api/key/pause/new` and
  `/remove`), and with a `LoginGuard` of its own, so a good
  read-only key doesn't reset the count of an old pause key on the same computer.
  - **What it opens:** `Access::kPauseKey`, which is `/api/pause`: GET says whether blocking is on and how many seconds are
    left, POST takes `blocking=off` with `minutes` (1 to 1440, the dashboard's limit for a timed pause) or `blocking=on`. Anything
    else is a 400 (`clients::readPauseRequest()`), so it can't pause without an end.
  - **Nothing else opens `/api/pause`,** not a session and not Basic Auth: both are added by a browser on its own, and programs
    can't be asked for `X-Requested-With`. A website doesn't know the key, needs a preflight for the header,
    which gets no CORS answer, and a foreign `Origin` or `Referer` is refused as well.
  - **What it does** is the pause of the dashboard (`ClientTable::pause()`): profiles, bedtimes, bans and rewrites go on. It is no
    login of the owner, and not a change that a follower has to ask for (§8.7): a pause counts for the board that is asked.
  - **Log:** a line (info) for each pause and each early end made with the key, with the address. Not for a pause that runs out, and
    not for GET, which comes every 30 seconds.
  - **Accepted:** whoever has the key, or reads it from the air, can keep ad blocking off for everyone until it is removed
    or replaced, and for up to 24 hours more: a running pause goes on, as it may be the owner's by then, and is ended on _Home_. Firmware
    1.0.0 ignores it, and its BOOT reset leaves it in NVS.
- **Health endpoint** (`GET /api/health`) is the one data route without a login, for
  uptime monitors that shouldn't hold the admin password. It returns a fixed set of
  fields (`diag::writeHealthJson()`; a native test fails on any other key): an
  overall `ok`, issue codes (`diag::evaluateHealth()`), firmware version and build
  commit, uptime, blocking on/off, blocklist size / last result code / age / hours to
  the next update, whether DNS is encrypted or on plain fallback, heap and PSRAM,
  RSSI, clock sync, a reset-cause code, DNS totals since boot, rolling answer and
  upstream latency, cache size, sockets in use, flash use, chip temperature, Wi-Fi
  reconnects, boot and crash counts, liveness and OTA state. Never client IPs or
  MACs, host or query names, settings, URLs, the restart summary or crash details;
  every string value is a sanitized code (a native test fails on any other key, and
  on dots or colons in any string but `version`). It changes nothing (any method but
  GET gets 405), keeps the Host check (DNS rebinding), sends no CORS header (other
  sites' scripts can't read it) and `Cache-Control: no-store`.
  - **Cost per request is bounded and allocation-free:** atomic counters and
    snapshots, a 1.5 KB static buffer (no `String`), 16 `lwip_fcntl()` probes for the
    socket count and one temperature read. What would cost more is measured by the
    maintenance task instead: LittleFS usage every 10 min (a block walk), the
    10-minute drop rise every minute; the OTA state (a flash read, which stalls the DNS
    core's cache) once at boot. The web task stays the only one a poller can occupy.
  - **What feeds it:** the DNS tasks record answer latency into a fixed 256-slot ring
    (`diag::LatencyRing`: one `fetch_add` and two relaxed stores, no lock), dns_up
    records upstream latency into a second one; `bootCount`/`crashCount` and the
    rolled-back image id are written to NVS once in `setup()` (`diag::recordBoot()`,
    `diag::rolledBackThisBoot()`), never on the DNS path.
  - **`wifi_weak` is an average** (`diag::WifiSignal`): it starts after 5 minutes below -80 dBm and ends after
    5 minutes above -75 dBm, so a signal that jumps doesn't raise an alarm again and again. Time without
    Wi-Fi doesn't count. Up to v0.10.0 one reading below -80 dBm was enough. Which access point it is (BSSID,
    channel) is only in `/api/stats`, after the login: a BSSID can tell where somebody lives.
  - **Not measurable:** datagrams lwIP drops when the UDP receive queue (16, §4.1) is
    full (`CONFIG_LWIP_STATS` is off in the prebuilt libs); `udpDropped` counts what the
    board itself discards. Replies lwIP refused to send are `dns.sendFailed` in
    `/api/stats`. `task_stalled` is mostly a last word: the software watchdog restarts
    the board soon after (§4.3), and a stalled web task can't answer at all.
  - It also answers during first-boot setup; that leaks nothing more: the setup state
    itself isn't in it, and the setup code only ever goes to the serial console.
- **Firmware OTA:**
  - Browser upload and ArduinoOTA require the dashboard password and OTA password
    respectively.
  - **Signed updates:** see the end of this section. ArduinoOTA doesn't check signatures: it needs
    `OTA_PASS` and is off until that is set.
  - **Update check from the dashboard:** when it opens, the page reads `update.json` from
    `UPDATE_BASE_URL` (GitHub Pages, published by `release.yml`), compares versions,
    downloads the firmware into browser memory, checks its size and SHA-256 against
    `update.json`, and uploads it to `/api/firmware` (password required, same health check
    and rollback). It goes through the browser because GitHub release downloads send
    no CORS headers while Pages does; the device itself never contacts the update
    site. The page's CSP allows `connect-src` to the device, that one origin and the names of §5.10 only
    (`auth::urlOrigin()` builds it and refuses anything but `http(s)://host[:port]`).
    _What's new_ reads `changes.json` from there when it is tapped: the version sections of `CHANGELOG.md` up to that release as
    plain text (`tools/make_changes_json.py`, called by `tools/build_site.sh`). Not from raw.githubusercontent.com: that would be one more
    origin in the CSP, and `main` has text about what isn't released.
    The page brings its own SHA-256, because WebCrypto needs a secure context and the page is plain
    HTTP. A file chosen by hand has nothing to be compared with; the device rejects a damaged image
    when it verifies the image's own hash before switching slots. SHA-256 and size only find damage: they come
    from the same site as the file. Who made it is what the board checks (Signed updates).
  - **What an upload is checked for:** before the first byte is written, the image magic, the chip and the
    app descriptor (`update::FirmwareHead`): a factory image starts with the bootloader, which has the
    same magic, and Arduino's `Update` checks nothing else. The image hash is checked, and the slot switched, only when
    the whole request is there (`update::FirmwareUpload`): a second file in it, a lost connection or an ended
    session leaves the running version in place. The answer says which
    it was: 400 for the wrong or a damaged file, 507 if flash couldn't be written.
  - **Skipping versions:** the check always offers the latest release, so releases
    must be installable from any older version over the air. `update.json` carries
    `minUpdateFrom` (from `installer/min-update-from`: oldest version allowed to
    install it from the dashboard; raised for releases that need a USB flash) and
    `schema` (its own format). Dashboards from v0.1.3 refuse a release that needs
    USB from their version, or an unknown schema, and link the release notes.
  - **Rollback:** the prebuilt bootloader has `CONFIG_BOOTLOADER_APP_ROLLBACK_ENABLE`.
    Arduino's `verifyRollbackLater()` hook is overridden, so a new image stays
    "pending verify" until it has had Wi-Fi, a running DNS service and a dashboard
    that answers for 60 s (`diag::otaVerdict()`): the board's own request
    (`GET /api/stats` → 401), or one of the owner after that minute. The owner's counts if it passed the login and
    `handleClient()` has returned (`diag::OwnerAnswered`): a handler that hangs or crashes, a stranger, the login page and
    the help page prove nothing. Without it a board whose own request never gets through would refuse restarts
    and updates for ever. Only then is `esp_ota_mark_app_valid_cancel_rollback()` called. Upstream
    reachability is deliberately not required (an ISP outage must not roll back
    good firmware). A crash loop rolls back, and so do 5 minutes in a row
    without Wi-Fi or DNS (from the start, if they never came: `diag::OtaOutage`). A shorter loss doesn't, however
    long the trial already takes: anybody in radio range can cause one. A
    dashboard that doesn't answer only delays the verdict: any LAN host can keep
    the single web task busy, and must not be able to force a downgrade that way;
    an image whose dashboard really is broken stays pending and the bootloader
    rolls it back at the next restart. An `esp_timer` armed at the start of
    `setup()` (and stopped at its end) rolls back after 10 minutes: `setup()`
    retries a known Wi-Fi network forever, and a new image stuck there would
    otherwise leave the LAN without DNS until a power cycle.
  - **No restart on request during the trial:** any restart while the image is pending makes the
    bootloader go back, however good it is. So everything that restarts because somebody asked asks
    `HealthSources::restartAllowed()` first, before it saves anything: settings that need a
    restart, an import with such settings, the Restart button, Forget Wi-Fi, empty storage and
    another firmware upload get a 409 (`Dashboard::mayRestart()`); the BOOT reset, the scheduled reboot, the
    end of a static IP trial and ArduinoOTA wait. Faults of the new image (Wi-Fi down for 10 minutes, a
    stuck task other than the web task, which any LAN host can hold up) restart at once, and so does the setup portal, which only opens when
    the image has no Wi-Fi: going back is right there. No request marks an image valid; one of the owner only
    stands in for the board's own (above), and Wi-Fi, DNS and the minute are needed all the same.
    `PendingUpdateTest` (tools) lists every call that restarts the board.
- **Signed updates** (`update::SignedFile`, `platform::EcdsaVerifier`): from 1.0.0 on a board refuses an
  update that isn't signed with the project's key, also if GitHub Pages, the download or `update.json`
  was changed.
  - **Trailer:** the release `.bin` ends with 128 bytes: target (16), version (16), signature (80, DER),
    `S3ADBLOCK-SIG-1\n` (16), each filled up with NULs and refused if anything else follows. So one file serves the
    dashboard, a choice by hand and the GitHub release, and `update.json` stays as it was. Versions
    before 1.0.0 install it too: the image says itself how long it is, and what follows is ignored.
    The last line is at the end so that a later format can have another length; a board that
    doesn't know the format says so.
  - **Signed** is ECDSA P-256 over the SHA-256 of `esp32-s3-adblock firmware v1` (32 bytes with NULs), target,
    version and the SHA-256 of everything before the trailer. The **target** (`FW_TARGET` in `platformio.ini`, the
    only place) keeps a genuine firmware for another board with the same chip from being installed.
    The **version** keeps a changed site from offering an old, genuine firmware as a new one.
  - **Check:** the file is hashed while it is written. When the whole request is there and before
    `Update.end()`, the signature is tried with the main key, then the spare. If it fails, `Update.abort()` leaves the
    slot without its first 16 bytes and the boot slot as it was.
  - **Exceptions** are for a file chosen by hand, each after a question: `?allow=older` (an older version of the
    project) and `?allow=unsigned` (any firmware for this chip: self-built, another target, 0.10.0). The page never sends
    either for a download. "Older" is only checked if the running version is strictly X.Y.Z: a build that calls itself
    `1.2.0-dev` or the like also takes an older release of the project without a question.
  - **Couldn't be checked** (`Signature::kFailed`: out of memory, or any mbedTLS error that says nothing about the
    signature): 507 and "try again", never accepted as signed.
  - **Keys:** `signing/main.pub.pem` and `signing/spare.pub.pem`, built in by `tools/embed_signing_keys.py`. Both
    `NOT SET`: a build without keys, which accepts any firmware (`signedUpdates` in `/api/stats` is false).
    Anything but two different P-256 keys or twice `NOT SET` stops the build. A fork makes its own with
    `tools/make_signing_keys.sh`, or uses `--none`; a build with this project's keys still takes the fork's
    files after the question.
  - **Signing:** the job `sign` in `release.yml`, in the environment `release-signing`, with openssl and nothing
    from the repository or the build but the file to sign. Without the secret, without public keys, or if any earlier
    release (from `installer/min-update-from` on) wouldn't accept the signature, the workflow stops before
    anything is published (`tools/firmware_signature.py`). `tools/build_site.sh` checks again at every Pages deploy.
  - **A lost key never cuts a board off:** the spare takes over, and every board knows it. After two lost keys, or both
    at once, a file chosen by hand still works (skill `release`, Signing keys). The other way round, a release from
    before a change of the keys looks as if somebody else had signed it: going back to it needs the question
    (`allow=unsigned`, `board_update.py --other-key`).
  - **Not covered:** whoever controls the GitHub account, the workflow or the secret; a manipulated build tool (what it builds gets signed); USB and the web installer; ArduinoOTA;
    a session that sends `allow=unsigned`; the update to 1.0.0 itself, as 0.10.0 checks nothing.
- **Blocklist and upstream integrity:** HTTPS/DoT/DoH with certificate verification.
  The blocklist also has a CRC check (integrity only; authenticity comes from TLS).
- **Network input hardening:**
  - Every DNS parser read is bounds-checked, and the parsers are fuzzed with the
    malformed cases in the native tests.
  - Upstream replies must match the in-flight ID and question.
  - The UDP/53 server answers only private, link-local and loopback source
    addresses (`util::isPrivateIpv4`; no open resolver if the device is ever exposed).
  - The 32-slot pending pool is shared fairly when it runs short
    (`clients::InFlightLimiter`): a UDP client holding its share (half) is refused
    once no more than a quarter of the pool is free, so a noisy device asking for
    random names during an upstream slowdown no longer gets everyone else SERVFAIL.
    While the pool has room a client may go past its share: a hard cap of 16 gave a
    browser resolving 40 new names at once SERVFAILs on an idle network (measured
    on the board). Half, not less, because a router relaying DNS is one client.
  - After 16 datagrams in a row `dns_io` yields one tick, so a UDP flood can't starve
    `dns_up` and the maintenance task on core 1 into a watchdog reset.
- **Names that devices give themselves** (§5.9) are hostile input from anybody at home:
  - The parsers read fixed buffers without allocating, refuse what doesn't fit, and are fuzzed (`discovery`).
  - **The work for one packet is bounded,** not only its length: 32 records, each instance once, words only in the first 64
    bytes of a text. Tests and the fuzzer count the steps (`kMaxDiscoverySteps`). Before that, a few made-up answers could
    have held `loop()` up until the watchdog restarted the board.
  - **What remains:** a device can appear under the name of another one, and push wrong names and types into the
    display. It gains nothing else by it. The owner's own name always wins; bans and profiles go by the MAC.
    **A wrong claim stays** until the same source or a better one says something else, also after a restart. One forged
    answer as a Chromecast is enough. The remedy is a name from the owner, or switching the setting off and on.
  - Flash is written at most once per hour, whatever is sent (and before planned restarts).
  - The names are private: only `/api/stats` has them, behind the login.
- **Two blockers** (§8.7):
  - The copy is encrypted and authenticated in both directions. Somebody **without the key** who
    pretends to be the main board, changes or replays answers can only stop the copying (`follow_stale` after a day).
  - The key never travels between the two blockers. It does cross the network twice while pairing, to the
    browser and from there to the second board, over plain HTTP like the dashboard login: who records that has the key.
    There is no forward secrecy: with the key, answers recorded earlier can be read too.
  - **Whoever has the key can change the settings of every follower**, the DNS server included, by answering
    at the main board's address. Withdrawing the key on the main board doesn't stop that: a follower goes on
    trusting it. So if a follower is lost or stolen: withdraw the key **and** stop following on every other
    follower, then pair again with a new key. One key per follower, which can be withdrawn alone, is for later.
  - What can be seen: that one blocker follows another, when it asks, and the **length** of the answers,
    so also when something was changed and about how many entries there are.
  - The follower's key is in its flash, unencrypted like the Wi-Fi password. Whoever holds that board, or
    knows its dashboard password, can read the copied settings: rules, device names, profiles.
    Withdrawing the key on the main board ends that for later changes only.
  - The follower never gets a login of the main board, and nothing it sends changes anything there.
    Whoever has the main board's password decides about both.
- **Secrets:**
  - `secrets.h` is gitignored, and CI uses `secrets.example.h`.
  - Passwords are never logged or returned by the API.
  - The repo's pre-commit config refuses commits containing `secrets.h`.

### 9.1 Wi-Fi setup pages

`web::runSetupPortal()` opens the network `S3-AdBlock-XXXX` when there are no Wi-Fi details, or
new ones didn't work. It has no password, so anyone near can use it until the board joins.
`portal::Flow` judges every form (native tests, fuzz target `portal`); `src/web/portal.cpp`
moves bytes and drives the radio. Nothing is saved before the last step; after a reset with the
BOOT button that is a press of it (§8.4).

- **No script needed.** Links and forms only; scripts add "Show password" and typing hints.
  Any unknown address answers 200 with the first page, which makes phones open it by
  themselves. No page may be cached.
- **Network names are hostile input**: 32 bytes of anything. `Html::text()` escapes markup and
  replaces invalid UTF-8, control characters and direction marks. Forms carry the name as
  hex, so the exact bytes come back.
- **Open twins.** Anyone near can put up an open network with the name of the home network; a
  blocker that joins it hands over all DNS traffic. So:
  - A password that was entered is always checked, saved and used, whatever the scan shows. For
    a typed name the scan can only ask for more, never for less (`Flow::needed()`).
  - Of several networks with one name the strictest security counts (`util::pickNetworks()`),
    and a network saved with a password stays protected even if only an open one is in sight.
  - With a password the station joins nothing below WPA2 (`WiFi.setMinSecurity()`, part of the
    station configuration, so it holds for every reconnect; WEP and WPA-only never worked).
  - Several access points with that name: the driver searches all channels and takes the strongest one
    that passes this limit (`WiFi.setScanMethod()`, `setSortMethod()`), at the start and after each lost
    connection. So a louder open twin still isn't joined. The blocker can't see whether the chosen one has internet (a repeater that lost its router). A connection that works is never left for a
    better one, and 802.11k/v roaming is off.
  - Joining without a password takes a form that said so (field `o`). A typed name with an
    empty password gets that page first.
  - NVS: the old name is removed first and the new one written last, so a power cut can't leave
    a name without its password. A name without a readable password counts as not saved
    (`portal/saved_wifi.*`).
  - A password saved for a network that really has none is a dead end on purpose: holding BOOT
    for 10 s, also while the setup pages run, clears the details (§8), and the page says so.
    A client that sends its request slowly can interrupt the hold: hold again.
- **Anyone nearby can listen.** The network is open and the pages are plain HTTP, so the Wi-Fi
  password and the blocker's password can be read from the air while they are sent. The
  board can't avoid it: a phone would warn about its certificate, and a password for the
  setup network would have to be printed on each device. The window is short: the network
  closes once the board has joined.
- **Forms** with an `Origin` other than the page's own host are refused
  (`portal::formAllowed()`); a missing one or `null` passes. The board's DNS answers every name
  and a phone opens the page under one of its own (captive.apple.com), so "own host" is the
  request's `Host`: this doesn't stop DNS rebinding. Pages can't be framed.
- **Bounds:** 2 KB per form (`BoundedRoute`), one 1.4 KB buffer per page instead of the whole
  page in internal RAM, 8 s per page (also inside a piece, with a client that reads nothing),
  15 networks.
- **Search again** (`portal::SearchGate`): 1 s after the answer the board scans with the setup
  network still up (AP + station), 120 ms per channel and 100 ms back on its own, about 3 s in
  all. It is given up after 8 s, and the next one has to wait 15 s, because it disturbs
  everyone on the setup network. It is a POST, so a page loaded again doesn't start one.
- **Why a join failed** (`util::JoinWatch`, from the events of the 30 s attempt; the setup
  network opens in the same start, so nothing is stored):

  | Page says                           | Events                                                                                                           |
  | ----------------------------------- | ---------------------------------------------------------------------------------------------------------------- |
  | Probably the wrong password         | the key handshake failed (15, 204) at least twice and more often than anything else, never "not found" or joined |
  | Couldn't find it                    | only `NO_AP_FOUND` (201)                                                                                         |
  | Joined, but no address              | still joined at the end, for 10 s or more, without an address                                                    |
  | Found, but its security doesn't fit | only 210 and 211: below WPA2, not the kind that was saved, or a mesh router that is still starting               |
  | Couldn't join, cause isn't clear    | everything else, `AUTH_FAIL` (202) included: a router that refuses new devices sends it too                      |

  No event proves a wrong password: lost frames end a handshake the same way, hence "probably".

- **The new address isn't shown.** The board has one radio: joining moves the setup network to
  the router's channel, phones may drop off just then, and a page that promises an address
  would often never arrive. So "Saved" is the last page, the board restarts, and if joining
  fails the setup network comes back with the reason.
- With saved details and nobody on the setup network, the board restarts and tries again
  every 3 minutes. "Try … again" does that at once.

---

## 10. Failure handling

| Failure                                                          | Behaviour                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                              |
| ---------------------------------------------------------------- | ------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------ |
| **Wi-Fi drops**                                                  | The Arduino core retries on some disconnect reasons but gives up for good on others (e.g. 210 while a mesh router reboots), so the independent Wi-Fi supervisor retries (even during a blocklist download) (`util::WifiSupervisor`: 10 s, 20 s, then every 30 s, logging the router's reason; a retry waits up to 30 s while the board is associated and waiting for DHCP, which a booting Deco took 25 s to answer) and reboots after 10 min without Wi-Fi (a never-configured device opens the setup portal). At boot, credentials that have joined before (NVS `wifi/joined`) are retried indefinitely (30 s per attempt including DHCP, 5 s doubling to 30 s between attempts) whatever the disconnect reason, since a rebooting mesh router fails handshakes with reasons 15/204 that look like a wrong password; only new credentials open the portal (`util::JoinRetryPolicy`), which says why as far as that is known (§9.1). Each attempt searches all channels for the strongest access point (§9.1) instead of stopping at the first one found: up to about 2 s, by the 120 ms per channel (not measured yet). New details for a known network: hold BOOT for 10 s or the dashboard's Forget Wi-Fi. `dns_io` keeps running (nothing to receive). DoT sessions fail and are lazily reopened. |
| **One upstream fails**                                           | Health FSM marks it Degraded → Down; the chain moves to the next one; backoff probes bring it back.                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                    |
| **All encrypted upstreams fail** (e.g. port 853 and 443 blocked) | Plain-UDP fallback with a loud log and a warning on the dashboard, or SERVFAIL in strict mode. The cache keeps serving hits either way.                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                |
| **All upstreams fail** (internet down)                           | Cache hits still served; names asked for before get their last answer for up to a day (§7.4), all others SERVFAIL after 2.5 s so clients fail fast instead of hanging. Blocked names are still blocked.                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                |
| **Blocklist download corrupt / truncated / wrong format**        | Validation fails, temp file deleted, old list stays live, result shown on the dashboard, retry hourly (max 6), then next day.                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                          |
| **Power loss during swap**                                       | Boot-time recovery: valid live file → use it; else valid `.old` → restore it; else start with an empty list (fail open) and schedule an immediate download.                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                            |
| **Flash full or failing** (rules, bans)                          | The change is refused (507 "not saved: storage is full or failing"); the previous list stays in memory and on flash (§8). A rewrite still applies, says it is not saved yet, and is retried every minute. A timed allow rule ends on time whatever flash does (§6.1).                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                  |
| **Start hangs before Wi-Fi runs**                                | After 2 min one restart without the custom rules (§4.3), which stay on flash; the dashboard and `/api/health` say so.                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                  |
| **No memory for a rule edit, import or export**                  | Refused (507 "… not enough free memory"); the lists stay as they were.                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                 |
| **Main blocker gone, empty or not readable** (§8.7)              | The follower keeps what it has and goes on blocking; the dashboard says why, `follow_stale` after 24 h.                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                |
| **Storage can't be mounted**                                     | Tried three times, never formatted unasked (§8.5): DNS without lists, `storage_unreadable`.                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                            |
| **Rule, ban, name, rewrite or profile file unreadable at boot**  | Logged; the lines that were read apply. The file is not overwritten: edits read it again first and are refused (507) while that fails; a settings import replaces it, for rewrites also `POST /api/rewrites/reset` (§8.1), for bans `POST /api/bans/reset`, for device names `POST /api/devices/reset` (§5.9), for profiles `POST /api/profiles/reset` (§5.11). The timed allow rules are in no export: _Try again_ on the allowlist card gives up what can't be read of them (§6.1).                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                  |
| **Hourly totals unreadable, damaged or not saved** (§4.5)        | Logged; counting starts from zero, or is tried again an hour later. Nothing else depends on them.                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                      |
| **DNS can't start** (port 53 closed)                             | Tried again every 10 s. `/api/stats` has `"dnsRunning":false`, `/api/health` lists `dns_down`; the dashboard keeps working.                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                            |
| **PSRAM missing / wrong memory_type**                            | The boot log prints an error (check `qio_opi`); the DNS service can't allocate its cache and does not start. The firmware requires the N16R8's PSRAM.                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                  |
| **Clock not synced**                                             | DoT still works (validity dates are only checked once synced; see §7.1); the scheduler does nothing until sync; the dashboard shows "time not synced". NTP uses `pool.ntp.org` plus hard-coded `time.cloudflare.com` IPs (162.159.200.1, 162.159.200.123), so it works even if the device's own DNS is not ready.                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                      |
| **Task hangs**                                                   | TWDT panic → core dump to flash (`coredump` partition) → reboot. The dump is decoded on the Mac (see the `debugging` skill).                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                           |
| **Bad firmware**                                                 | App rollback (§9).                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                     |
| **Device's own lookups** (blocklist host, NTP pool)              | The station interface's DNS server is set to `127.0.0.1` (re-applied every minute after DHCP renewals), so they go through our own pipeline and over DoT. `CONFIG_LWIP_NETIF_LOOPBACK` is enabled in the prebuilt libs.                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                |

---

## 11. Memory budget

**Small allocations fill internal RAM first.** `malloc()`, `new`, `String` and `std::vector`
take blocks up to 4 KB from internal RAM and only larger ones from PSRAM
(`CONFIG_SPIRAM_MALLOC_ALWAYSINTERNAL` 4096), and nothing is kept back for drivers
(`CONFIG_SPIRAM_MALLOC_RESERVE_INTERNAL` 0). 2 × 1000 long rules as `String`s took 277 KB of
it; the next boot hung in `WiFi.mode()` (2026-12). So data that grows with user input is one
block from `platform::kLargeMemory` (`util::Block`, `rules::RuleList`), never one object per
entry, and it is passed on as a `RuleListPtr` or streamed, not copied. The threshold itself
stays: lowering it would move small driver and hot-path objects to slow memory.

### Internal SRAM (512 KB; ≈ 300 KB heap free after Wi-Fi start — _measure on hardware_)

| Item                                                                                                        | Estimate    |
| ----------------------------------------------------------------------------------------------------------- | ----------- |
| Wi-Fi + lwIP buffers (part offloaded to PSRAM by `SPIRAM_TRY_ALLOCATE_WIFI_LWIP`)                           | 60–90 KB    |
| Active TLS session (mbedTLS buffers are internal-only in the prebuilt libs, 16 KB in + 16 KB out + context) | ≈ 45 KB     |
| Transient second TLS session (failover, or the HTTPS blocklist download)                                    | ≈ 45 KB     |
| Task stacks (dns_io 6 + dns_up 12 + dns_tcp 6 + web 10 + Wi-Fi supervisor 4 + loopTask 16 KB)               | 54 KB       |
| Query pool (32 × 512 B) + queues + in-flight table                                                          | ≈ 20 KB     |
| Web server, mDNS, ArduinoOTA, misc                                                                          | ≈ 30 KB     |
| **Headroom**                                                                                                | ≈ 60–100 KB |

Lowest free stack measured (before an ended timed rule was taken out of the published set
instead of building a new one), with 2 × 1000 long rules imported and timed rules ending: Wi-Fi
supervisor 2,120 of 4,096 bytes, `web` 3,040 of 8,192, `dns_io` 3,300 of 6,144.
Later `web` had 2,888 left. The deepest path since then, a help page answer that explains a name, needs
about 6 KB by its frames, and 1 KB more if the list is read from flash (§6.3), so `web` has 10 KB now.
The look at cached answers (§5.13) adds about 0.8 KB to that path, also by its frames.

The forwarder keeps at most two TLS sessions open (`maxTlsConnections`). The daily
blocklist download adds a third for its duration. A TLS session needs two 16 KB
blocks in one piece each, so watch the largest free block (`heapBlock` in
`/api/stats`), not only the free total.

### PSRAM (8 MB)

| Item                                                                        | Default                                                                                                                                                                                                                              |
| --------------------------------------------------------------------------- | ------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------ |
| Blocklist index (one buffer; up to 2 during swap if free)                   | 1.9 MB at 400k names; cap 900k names (3.9 MB)                                                                                                                                                                                        |
| Response cache: 32-byte entries, links, and payload arena                   | 608 KiB + 2 MiB                                                                                                                                                                                                                      |
| Pending-query pool (32 slots × ~5.7 KB: query, rewrite chain, reply buffer) | 0.18 MB                                                                                                                                                                                                                              |
| DNS rewrite table (64 entries × ~550 B)                                     | 35 KB                                                                                                                                                                                                                                |
| Profiles (§5.11): 8 profiles, 96 devices                                    | 36 KB; an edit briefly needs 75 KB more, an export up to 96 KB                                                                                                                                                                       |
| Help page (§5.12): 16 requests, 2 × 32 devices                              | 9 KB                                                                                                                                                                                                                                 |
| Timed allow rules (32 entries × ~290 B, §6.1)                               | 9 KB                                                                                                                                                                                                                                 |
| Custom rules: text and hashes, both lists full of 253-character names       | up to 0.52 MB; an edit briefly needs another 0.27 MB, an import another 0.65 MB, an export ~0.55 MB (refused if they don't fit). The stats answer makes the rules' JSON while it sends (`rules::RulesJson`)                          |
| Devices (§5.9): 96 seen, 128 with a name or ban                             | ~47 KB; an edit, import or export briefly another 20 to 60 KB                                                                                                                                                                        |
| Found names (§5.9): 96 devices, 2 × 8 packets                               | 35 KB; a save briefly another 15 KB                                                                                                                                                                                                  |
| Query log ring (§4.4), allocated at boot                                    | 256 KB                                                                                                                                                                                                                               |
| Chart counters (§4.5), allocated at boot                                    | 96 KB: names 77, hours 9, days 1, devices 1, file buffer 8; +59 KB during a `GET /api/history`                                                                                                                                       |
| `GET /metrics`, `GET /api/summary` (§4.6), only during the answer           | 12 KB, 1.3 KB                                                                                                                                                                                                                        |
| Following (§8.7), only while a copy is made or taken over                   | as an export or an import; nothing in between                                                                                                                                                                                        |
| Settings import buffer (only while an import runs, §8.1)                    | up to 0.64 MB, sized from the request; refused with 507 if it does not fit                                                                                                                                                           |
| **Free**                                                                    | about 0.8 MB at the largest list, 900k names (3.68 MiB list + 2.59 MiB cache + log + counters + pools), before Wi-Fi/lwIP buffers offloaded to PSRAM. Two such lists never fit: the update swaps through the file-backed bridge (§6) |

### Sockets (lwIP: `CONFIG_LWIP_MAX_SOCKETS = 16`, fixed in the prebuilt libs)

| User                                                                                | Sockets   |
| ----------------------------------------------------------------------------------- | --------- |
| DNS: UDP/53, TCP/53 listener (backlog 1) + 2 connections, 2 wake sockets + 1 sender | 7–8       |
| Upstream: active DoT/DoH (+1 transient on failover), plain UDP when used            | 1–3       |
| Web server: listener + client + up to 2 queued connections (backlog 2, was 4)       | 2–4       |
| ArduinoOTA (+1 TCP connection while an OTA upload runs)                             | 1–2       |
| Blocklist download (esp_http_client), or asking the main blocker (§8.7): one task   | 1         |
| **Total**                                                                           | **12–18** |

Steady state is about 11. The names of devices (§5.9) need none: two raw UDP pcbs of the 16
(`CONFIG_LWIP_MAX_UDP_PCBS`), which sockets use too. The 17–18 worst case needs everything at once (both TCP/53
connections busy, a failover TLS session, the 02:00 download, an ArduinoOTA upload and
a browser burst); then a `socket()` call fails and its user retries (an upstream
connect counts as a failed attempt). This is why TCP/53 is limited to 2 concurrent
connections. Connections waiting in a
listen queue count too: lwIP allocates a netconn for each one before `accept()`
(`MEMP_NUM_NETCONN = CONFIG_LWIP_MAX_SOCKETS`). Arduino's WebServer listens with a
backlog of 4, so `platform::setListenBacklog()` shrinks it to 2 after
`gServer.begin()` (1 made a browser's second parallel request wait 1 s: lwIP
counts it from its SYN until the idle-priority web task accepts it); TCP/53
listens with 1. The rollback health check's local request
to the dashboard (only while a new image is pending verification) uses one more.

### Flash (16 MB)

```
# Name,    Type, SubType,  Offset,    Size       (partitions_16MB.csv)
nvs,       data, nvs,      0x9000,    0x5000     20 KB   settings, Wi-Fi, ETag
otadata,   data, ota,      0xe000,    0x2000      8 KB
app0,      app,  ota_0,    0x10000,   0x400000    4 MB   firmware slot A
app1,      app,  ota_1,    0x410000,  0x400000    4 MB   firmware slot B
spiffs,    data, spiffs,   0x810000,  0x7E0000  ~7.9 MB  LittleFS: blocklists, custom rules, rewrites, totals of hours and days
coredump,  data, coredump, 0xFF0000,  0x10000    64 KB   crash dumps
```

- **App slots:** the current firmware is about 1.8 MB, so a 4 MB slot is
  comfortable.
- **Filesystem partition:** it keeps the label `spiffs` and subtype `spiffs`.
  Arduino's `LittleFS.begin()` looks for the `spiffs` label by default, and changing
  label or subtype would wipe the stored list.
- **Build flags:** the S3 env uses `board_build.arduino.memory_type = qio_opi`
  (quad flash, octal PSRAM); `opi_opi` would boot-loop an N16R8. GPIO 35–37 are
  used by the octal PSRAM and must not be used.

---

## 12. Design patterns and why

| Pattern                                                | Where                                                                                                             | Why                                                                                                                                             |
| ------------------------------------------------------ | ----------------------------------------------------------------------------------------------------------------- | ----------------------------------------------------------------------------------------------------------------------------------------------- |
| **Hardware-abstraction interfaces**                    | `lib/core/hal/*.h` (`IClock`, `IRandom`, `IKeyValueStore`, `IFileSystem`, `IHttpClient`, `ITransport`, `ILogger`) | Core logic compiles and is tested on macOS with fakes; time, randomness and I/O become deterministic in tests.                                  |
| **Dependency injection** (constructor)                 | every core class; wired in `src/main.cpp` (composition root)                                                      | No hidden globals; tests swap in fakes; ownership and lifetimes are explicit.                                                                   |
| **Strategy**                                           | `ITransport`: DoT / DoH / UDP                                                                                     | Add a provider or transport without touching the chain logic.                                                                                   |
| **Chain of responsibility / fallback chain**           | `upstream/forwarder`                                                                                              | Ordered failover DoT → DoT → DoH → UDP with per-link health.                                                                                    |
| **State machine**                                      | upstream health (§7.2), updater (§6.3), Wi-Fi supervisor                                                          | Explicit states and transitions are easy to test and reason about; no tangled flags.                                                            |
| **Circuit breaker with exponential backoff + jitter**  | health FSM                                                                                                        | Stops hammering a dead upstream; recovers automatically.                                                                                        |
| **Double buffering + atomic pointer swap (RCU-style)** | blocklist index                                                                                                   | Lock-free reads on the hot path; an update is all-or-nothing.                                                                                   |
| **Producer/consumer with fixed-size queues**           | `dns_io` ⇄ `dns_up`                                                                                               | The receiver never blocks (only 16 datagrams of socket buffer); bounded memory; back-pressure → SERVFAIL when full instead of unbounded growth. |
| **Object pool / slab allocator**                       | query pool, cache entries and payload arena                                                                       | No `malloc` in the DNS hot path; no fragmentation over weeks of uptime (s60sc needed weekly reboots for this).                                  |
| **RAII**                                               | `Socket`, `TlsSession`, `PsramBuffer` (`unique_ptr` + `heap_caps_free`), `FsFile`, `MutexLock`                    | Every exit path releases sockets, TLS contexts and buffers; lwIP has only 16 sockets in total.                                                  |
| **Self-pipe wake-up**                                  | loopback UDP socket woken by `dns_up`                                                                             | Lets `dns_io` sleep in a single `select()` on both "client packet" and "reply ready".                                                           |
| **Explicit status values instead of exceptions**       | `ParseStatus`, `FormatError`, `UpdateReport`, `IoStatus`                                                          | Explicit error paths; no exception cost or surprises in embedded code.                                                                          |

---

## 13. Is an Unbound-style recursive resolver feasible here?

**Verdict: technically possible in memory, not practical. We do not build it.**

| Aspect         | Finding                                                                                                                                                                                                                                                                                                                                                                                                                                 |
| -------------- | --------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------- |
| RAM            | A trimmed Unbound-like cache (RRset ~0.5–1 MB, key cache ~0.2–0.5 MB, infrastructure ~50 KB) is about 1–2 MB. It fits in 8 MB PSRAM, so **RAM is not the blocker**.                                                                                                                                                                                                                                                                     |
| CPU for DNSSEC | ECDSA-P256 (algorithm 13: the root's zone keys excepted, most TLDs and large zones such as Cloudflare-hosted ones) verify takes **about 0.5 s or more per signature** on ESP32-class chips with mbedTLS (no ECC acceleration benefit; reports range 0.5–2 s). RSA-2048 verify is about 50–65 ms. A cold validated lookup needs about 3–6 verifications, so **1.5–4 s of CPU per new name**, during which the task cannot do other work. |
| Network        | A cold name needs root → TLD → authoritative referrals plus DS/DNSKEY fetches: about 6–15 round trips (0.3–1.5 s) before any crypto.                                                                                                                                                                                                                                                                                                    |
| Trust anchors  | Needs RFC 5011 automated root-key rollover with persistent state and correct time. A device offline across a KSK rollover stops validating everything.                                                                                                                                                                                                                                                                                  |
| Prior art      | No maintained Unbound/Knot port to ESP-IDF; lwIP ships only a stub resolver. Porting is a large, risky project.                                                                                                                                                                                                                                                                                                                         |
| **Privacy**    | **Recursion does not hide queries from the ISP.** The resolver talks to root, TLD and authoritative servers in plaintext UDP/53 from your home IP. QNAME minimisation hides the full name from the root and TLD servers, but every query still crosses the ISP's network in the clear.                                                                                                                                                  |

**How our design meets the same goal.** The goal is to keep the ISP from seeing
which names we look up.

- DoT/DoH encrypts every query between the device and the resolver.
- The ISP sees only a TLS connection to 1.1.1.1:853 or 9.9.9.9:853 (the SNI shows
  "cloudflare-dns.com", not the names inside).
- Padding (§5.6) further hides query sizes.

**The trade-off.** You move trust from the ISP to Cloudflare or Quad9, which see your
public IP and every name you look up.

- Cloudflare's 1.1.1.1 policy: no selling of data, IP logs purged within 25 h,
  independently audited.
- Quad9 is a Swiss non-profit that does not log client IPs and adds malware
  blocking.
- You choose the order on the dashboard; choosing Quad9 first is the more private
  default.

**What this does not hide from the ISP:** the IP addresses you then connect to, and
the server name (SNI) in your browser's own TLS connections. Only Encrypted Client
Hello, which is up to websites and browsers, or a VPN closes that gap.

**The light parts that are realistic, and adopted as optional features (§5.6):**

- Trusting and passing through the upstream's **AD bit** over an authenticated
  channel. This gives clients a "DNSSEC validated" signal without local crypto.
- **EDNS padding** of upstream queries (RFC 7830/8467).

---

## 14. IPv6 and other bypasses (documented for users in ROUTER_SETUP.md)

- **IPv6 DNS from the router:** many ISP routers advertise the ISP's IPv6 DNS
  servers through router advertisements (RDNSS) or DHCPv6. Dual-stack clients may
  use those and bypass the blocker entirely (upstream issues #40/#41).
  [ROUTER_SETUP.md](ROUTER_SETUP.md) gives the options:
  - set a custom IPv6 DNS in the router, if the firmware allows it;
  - otherwise disable IPv6 on the LAN;
  - or set DNS per device.
- **Browser secure DNS:** Chrome and Edge upgrade to DoH only when the system
  resolver is a known DoH provider, which our device is not, so they keep using
  it. §5.10 shows whether a browser's lookups arrive. Firefox is handled by the canary domain (§5.5). Users who manually enable
  "secure DNS" in a browser bypass the blocker by design.
- **Hard-coded DNS in apps/devices** (e.g. some smart TVs use 8.8.8.8) can only be
  stopped by router firewall rules, which is outside this device's control.

**No IPv6 on the station.** The web server already listens on `::` (Arduino's `NetworkServer`), so
switching IPv6 on (`enableIPv6()`) would open the dashboard on every IPv6 address at once. Before
that:

- Autoconfiguration is on in the prebuilt libraries: a router that announces a prefix also gives the
  board global addresses, which mDNS then announces. Unless the router filters, the dashboard can be
  reached from the internet.
- `static_cast<uint32_t>(remoteIP())` is 0 for every IPv6 client. The login limit, "Is it working?" and
  "this device" would take them all for one.
- The check of the Host header cuts at the first `:`, so an IPv6 address as host is refused.
- Port 53 stays IPv4 only.

**`<hostname>.local` says that it has no IPv6 address.** The mDNS component (espressif/mdns 1.13.1)
answers a question for one (AAAA) with the IPv4 address alone, and macOS waited 5 s for the rest at
every `getaddrinfo()`. RFC 6762 §6.1 wants an NSEC record there. `dns::appendMdnsNsec()` adds it (17
bytes) to the component's replies that carry our own address, and to nothing else. A linker wrap of its
private `mdns_priv_if_write()` (`src/platform/mdns_nsec.cpp`) brings it in: no socket, no heap, no task.

- Whatever isn't as expected goes out unchanged, also as soon as the interface has any IPv6 address.
- Replies to a port other than 5353 stay as they are. Such a question comes from a plain DNS program, and
  some (dnspython) refuse a whole reply because the name inside the NSEC record is compressed.
- After a name conflict the component calls itself `s3adblock-2`, and nothing is added for that name.
- `tools/mdns_wrap.py` compares the library's SHA-256 and stops the build at another one, because a
  linker doesn't notice changed parameters.
- Android probably still waits about 2 s, by its source: it asks for AAAA only over IPv6 multicast.
- It goes away once the component does it itself (list in `mdns_nsec.cpp`).

---

## 15. Platform notes and roadmap

**Why pioarduino (Arduino-ESP32 3.3.12, ESP-IDF 5.5.5).** The official PlatformIO
`espressif32` platform stops at Arduino-ESP32 2.0.17 on ESP-IDF 4.4, and Espressif
ended ESP-IDF 4.4 support in July 2024 (no more security fixes for mbedTLS or lwIP).
The community [pioarduino](https://github.com/pioarduino/platform-espressif32)
platform tracks current Arduino-ESP32 releases. It is pinned to one release zip by
URL (SHA-256 in `platformio.ini`), so builds stay reproducible; Dependabot can't
update it, so bump it by hand: pick a release at least two weeks old, check the
zip's SHA-256 against the release page, rebuild, and run the hardware checks.

Settings that did not change with the move (checked in the prebuilt `sdkconfig.h`
for `qio_opi`): 16 lwIP sockets, 6-datagram UDP receive mailbox (the DNS port gets 16,
§4.1), mbedTLS buffers in internal RAM, no `MBEDTLS_HAVE_TIME_DATE`, TLS 1.3 off, task
watchdog at 5 s on IDLE0, app rollback enabled. New: lwIP core locking is on.

**Planned (not implemented yet):**

- Answering DNS on IPv6 (needs more lwIP sockets; see the socket budget in §11).
- An optional DHCP server so the device can hand itself out as DNS when the ISP router
  locks the DNS fields.
