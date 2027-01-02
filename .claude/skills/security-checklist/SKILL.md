---
name: security-checklist
description: Security checklist for this firmware. Use before committing changes to the web dashboard/API, captive portal, OTA (firmware or blocklist), config/secrets handling, TLS/upstream code, or any parser of network input (DNS, HTTP, blocklist files).
---

# Security review checklist

Threat model and controls: [ARCHITECTURE.md §9](../../../docs/ARCHITECTURE.md). The
device sits in the path of every DNS query on the LAN: treat every byte from the
network as hostile.

## 1. Network input (DNS, HTTP bodies, blocklist files, upstream replies)

- [ ] Every read is bounds-checked against the received length; no `strcpy`, no
      unchecked `memcpy`, no `sprintf` (use `snprintf` and check the result).
- [ ] Lengths from the wire (RDLENGTH, label length, Content-Length, header count)
      are validated before use, and integer overflow is considered (`uint16` + 12).
- [ ] Name decompression has a loop/hop limit and never points forward past `len`.
- [ ] Upstream replies are accepted only if ID **and** question match an in-flight
      entry.
- [ ] Downloaded blocklists pass the full validation in the `blocklist` skill
      **before** they replace anything.
- [ ] Native tests cover malformed and truncated input for any parser you touched.
- [ ] The **work** per packet is bounded too: multiply the nested loops (places × table rows × records), and assume
      text that is no UTF-8. Count the steps in a test (`discoverySteps`); a slow parser in `loop()` ends in a watchdog restart.
- [ ] A new parser of untrusted input gets a libFuzzer target in `fuzz/` (and its name
      in the `fuzz.yml` matrix); after changing one, run `tools/fuzz.sh <target> 300`
      (Linux clang or Homebrew `llvm`). CI fuzzes PRs that touch `lib/core`.

## 2. Web dashboard / API

- [ ] Every state-changing route is **POST** and starts with
      `guard(Access::kAuth)` in `src/web/dashboard.cpp` (Host check, POST,
      `X-Requested-With: adblock`, Origin/Referer, session cookie or Basic Auth vs the PBKDF2 hash,
      per-client lockout, setup-code gate). Uploads use `check()` at
      `UPLOAD_FILE_START`, **and** their "done" handler starts with
      `uploadDoneAllowed()` (a request without a file part never runs the upload
      callback, so a flag from an earlier upload must not authorize it).
- [ ] Routes are registered with `route()` (`BoundedRoute`: 413 for bodies over 8 KB
      or a negative Content-Length, before the library buffers them), never
      `server.on()` / `onNotFound()`.
- [ ] Anything that checks a password (login, password change, future re-auth)
      goes through `verifyPassword()`: lockout + 1 s delay. Never call
      `PasswordStore::verify()`/`change()` on user input without it.
- [ ] Data GET routes call `guard(Access::kRead)` (login + Host check). Public
      (`Access::kPublic`, Host check only) are the page `/`, its script and font, `/api/health`, 404,
      `POST /api/follow/pull` (sealed with the pairing key, §8.7),
      and login and logout, which also run `postChecks()`. A new route goes into the table of
      `RouteAccessTest` (`tools/test_web_pages.py`), which fails for an unlisted one or another
      level. Never send `WWW-Authenticate` (it pops up the browser's login box over the page's own).
- [ ] `Access::kReadKey` stays with `GET /metrics` and `GET /api/summary`: totals only, no device, name,
      address or setting (ARCHITECTURE.md §4.6, §9). Wrong keys go through `verifyKey()`, never through the
      password's `LoginGuard`; a key is never logged, exported or taken from the address.
- [ ] `Access::kPauseKey` stays with `/api/pause`, which takes no cookie and no password (so no website can use a
      browser for it). The key can start a pause that ends, end one and see the state: no profile, ban, name or
      setting. Each change is logged, and the BOOT reset removes the key.
- [ ] The help page (`Access::kHelp`, `kHelpPost`; ARCHITECTURE.md §5.12) is the one place where
      something changes without a login. A new step there: only for the address that asks, bounded per
      device and in total, nothing that waits pushed out, no flash write, no name in a log line, the
      order of the checks in `check()` kept (`test_help_page_checks`).
- [ ] What such a route decides is in `lib/core/help`, not in `src/web/`, so that a native test fails when a check
      is gone. Whatever looks at the own block rules on behalf of somebody else calls `completeRules()` first: after a
      failed start `rules(false)` is empty, not true.
- [ ] A new route that changes something: does a second blocker copy it (ARCHITECTURE.md §8.7)? Then it calls
      `mayEdit()` right after the login check and goes into `LOCKED`, else into `FREE`
      (`test_a_follower_changes_nothing_that_is_copied`). A new settings key goes into `kCopied` or `kOwn` in
      `lib/core/follow/copy.cpp`; a key or password is never copied.
- [ ] The page still names the SHA-256 of its script (`integrity` in `load.js`), and the
      script and font routes use `sendVersionedHeaders()`.
- [ ] The page's CSP (`pageCsp()` in `dashboard.cpp`) keeps `connect-src` to
      `'self'`, the update origin and `http://*.<zone of the check>` (ARCHITECTURE.md §5.10) only; a new external fetch needs its origin
      added there deliberately, never a bare `*`; `test_page_csp` has the whole function.
- [ ] All values rendered into HTML are escaped (setup pages: `portal::Html::text()`); JSON strings are
      escaped (`q()` in `dashboard.cpp`, `util::JsonWriter` for the settings file); no markup from strings in
      `src/web/page/`, build elements with `h()`/`s()` (text only). `tools/test_web_pages.py` checks the pages
      (skill `web-ui`).
- [ ] Inputs are validated (domain syntax, IPs, numeric ranges), with the **same**
      function on every path that sets the value (dashboard and settings import:
      e.g. `config::validBlocklistUrl()`), including length limits of the storage it
      ends up in.
- [ ] The query log (browsing history) leaves the board only through `GET /api/log`
      behind `guard(Access::kRead)`: never in stats, health, exports, flash or a log
      line. Its privacy level is applied when writing, and a stricter one erases
      (`diag::QueryLog::setLevel()`); a new copy of names or clients needs the same
      (`diag::History::setLevel()` for today's lists in `GET /api/history`).
- [ ] Only a hold of the BOOT button removes the password (`web::resetAccess()`): no route,
      serial command or timer. A new step in that reset keeps the order of ARCHITECTURE.md
      §8.4 and gets the power-cut tests of `test_reset`. The setup after it saves nothing before
      the press of the button; a second form while one waits switches the button off.
- [ ] The station never joins below WPA2 when a password is saved: `WiFi.setMinSecurity()` before the only
      `WiFi.begin()`, no own choice of an access point (`bssid`) and no `esp_wifi_set_config()`. The BSSID stays
      behind the login (`/api/stats`), never in `/api/health` or a public page.
- [ ] Failed-login backoff still applies (per client + fixed 1 s delay); no endpoint
      leaks passwords, the password hash, the setup code, `OTA_PASS` or Wi-Fi
      credentials. The setup code is only ever printed to the serial console.
- [ ] Responses to unauthenticated users reveal nothing beyond the static page, its script and
      its font (no stats, config or clients). Two things tell the version: the names of script and
      font, which change with their content, so other sites must not be able to test for them
      (`Cross-Origin-Resource-Policy`, also on 404), and
      `GET /api/health`: exactly the fields of `diag::writeHealthJson()` (version
      and coarse status, no clients, names, settings or URLs; `test_health` fails on
      any other key). Never widen it without updating that test and ARCHITECTURE.md §9.

## 3. OTA

- [ ] Auth is checked at `UPLOAD_FILE_START`, every later chunk is ignored if it
      failed, and the done handler re-checks its own request.
- [ ] Rollback decisions (`diag::otaVerdict()`) never depend on something an
      unauthenticated LAN host can block (e.g. the single web task): that would
      let anyone force a downgrade. Only Wi-Fi/DNS missing for 5 min in a row roll back.
- [ ] Updates from the dashboard are signed (ARCHITECTURE.md §9), but a login can still install an
      unsigned file after a question: weigh anything that widens who can upload (new route, new auth path).
- [ ] With a signing key configured, the image hash is verified **before**
      `Update.end(true)`; on failure, `Update.abort()`.
- [ ] The rollback health check still gates `esp_ota_mark_app_valid_cancel_rollback()`: no request
      marks an image valid, and a restart on request waits (`restartAllowed()`). A request of the owner
      only replaces the board's own one: after the login, after 60 s, and once `handleClient()` has
      returned (`diag::OwnerAnswered`); never one without a login.
- [ ] ArduinoOTA stays disabled unless `OTA_PASS` is a real 10+ char password.

## 4. TLS / upstream

- [ ] No `setInsecure()`, no `skip_common_name`, and no `MBEDTLS_SSL_VERIFY_NONE`
      anywhere.
- [ ] A CA in the news (compromised or distrusted root)? The firmware's bundle is
      ESP-IDF's, fixed at framework release: add the root's exact common name to
      `util::kDistrustedRoots` (`lib/core/util/ca_bundle.h`), check it is in the
      bundle (`strings firmware.bin | grep '<name>'`), and expect `[tls] CA bundle:
N roots, M distrusted removed` at boot. Remove the entry once the framework
      bundle drops the root. Dependabot alerts on `certifi` only cover the dev tools.
- [ ] Certificate dates: the prebuilt mbedTLS doesn't check them;
      `TlsStream::peerDatesValid()` does once the clock is synced. A new TLS client
      path (not `esp_http_client`) must do the same.
- [ ] The verify hostname is set for every IP-literal connection.
- [ ] The plain-DNS fallback is logged and visible on the dashboard; AD is cleared
      on it.

## 5. Secrets

- [ ] `git diff --cached --name-only | grep -E 'secrets\.h$'` prints nothing.
- [ ] No real passwords, tokens, keys or Wi-Fi names in code, tests, docs or
      commit messages.
- [ ] New secret settings: compile-time default in `secrets.example.h`
      (placeholder), runtime value in NVS, never logged.

## 6. Resource exhaustion

- [ ] Fixed limits on queues, connections (TCP/53 ≤ 2, HTTP), cache, custom rules
      and client table; when full, degrade (SERVFAIL / 503 / replace the stalest
      entry) rather than allocate or stop working until a reboot.
- [ ] No unbounded `String` concatenation driven by client input.
- [ ] Every loop a client can keep alive has a **total** deadline, not only a
      per-call timeout (`sendAllWithDeadline`), and fits the 5 s watchdog.
- [ ] Shared pools give each client a share when they run short (`InFlightLimiter`:
      enforced only near exhaustion, so a lone busy client isn't refused on an idle
      board); a router relaying DNS for the LAN is one client, so shares are
      fractions, not small numbers.
- [ ] Health / circuit-breaker logic counts one failure per event, not per query
      stuck on it (`blameSilence()`): a burst must not take a provider down, least
      of all the encrypted ones (plain fallback leaks every name).
- [ ] Listen backlogs and transient sockets fit the 16-socket budget
      (ARCHITECTURE.md §11).

## 7. Lessons from past findings (check these patterns explicitly)

- **Bounded work:** loops over network input (replies per poll, frames per read)
  have a hard cap; blocking connects fit a time budget under the 5 s watchdog.
- **Per-client fairness:** one client (e.g. TCP pipelining, reconnect loops) must
  not drain shared pools; count resources until they are actually released.
- **Timeouts can't be skipped:** idle/partial-frame deadlines apply even while work
  is in flight.
- **Lock-free code:** store-then-load handshakes between threads need seq_cst
  atomics, not acquire/release.
- **Fail closed after partial steps:** if a step released a resource (e.g.
  `prepareSwap()`), every later failure path must restore it.
- **Lockouts:** never add a global lockout any client can trigger (DoS on the
  owner); throttle with fixed per-failure cost instead.
- **Defaults:** public placeholder passwords must never authenticate.
- **Transport security:** HTTPS only, including every redirect hop; no runtime
  scripts from CDNs on pages that flash firmware (vendor + pin by hash).
- **Untracked files:** never overwrite `src/secrets.h` (or other gitignored user files)
  without looking at it first.
- **Locks on the hot path** (audit 2026-11): file I/O or a log line under a mutex
  the DNS tasks take stalled every query. Copy under the lock, act outside it.
- **Third-party data is input too:** the daily blocklist build drops entries that
  would block the update site, DNS or NTP (`PROTECTED` in `build_blocklist.py`) and
  refuses size jumps; cache entries never mix checking-disabled answers with
  validated ones.
- **Shared cache, decisions per device:** what is allowed depends on the device and on rules that change. Decide
  when serving, never when storing (`dns::refuseAnswer()`).
- **A sinkhole address is an address:** `0.0.0.0` reaches the device itself on Linux and macOS, so don't use it to
  answer a name that an attacker controls.
- **Early randomness:** before Wi-Fi, `esp_random()` is pseudo-random; secrets made
  then use `bootloader_random_enable()`.

## 8. CI / GitHub Actions changes

- [ ] `.venv/bin/zizmor --persona=auditor .github/` and `.venv/bin/actionlint` are
      clean (also run by pre-commit and CI).
- [ ] New actions are pinned to a full commit SHA from the action's own repo, with a
      `# vX.Y.Z` comment (Dependabot updates both, after a 7-day cooldown).
- [ ] Job `permissions` are minimal, with a comment per scope; workflow default is `{}`. Every job
      with steps has `timeout-minutes`, every checkout `persist-credentials: false`.
- [ ] No `pull_request_target`/`workflow_run` triggers; no `${{ }}` in `run:` (pass it via `env:`).
      No caches in `release.yml`.
- [ ] The job `sign` stays alone with the private key: environment `release-signing`, `permissions: {}`, no
      checkout, no script or program from the repository or the build, no action but download- and
      upload-artifact. The secret is named in its one step only (`tools/test_firmware_signature.py`).
- [ ] No tool, page or workflow concludes from a missing signature that none is needed: whoever changes a
      release can cut it off. Only an explicit choice of a person skips the check.
- [ ] Nothing is published before `tools/firmware_signature.py check` has passed in the job `release`.
- [ ] `deploy-pages` looks its artifact up only once, and a run's artifact list can lag the upload
      (a failure in Dec 2026): keep the step "Wait until the Pages artifact is listed" before it in `pages.yml` and
      `release.yml`, and `actions: read` on those jobs and in `blocklist.yml` (a called workflow gets
      no more than its caller grants). The artifact name carries `github.run_attempt`, as
      `deploy-pages` refuses two artifacts of one name and a re-run would always fail.
- [ ] A new workflow that deploys Pages carries the published lists over (skill `blocklist`).
- [ ] A deploy job `needs:` every job whose failure should stop it (Pages after the
      release exists); attestation checks pin `--signer-workflow` and `--source-ref`.
- [ ] Keep the OpenSSF Scorecard (`scorecard.yml`) checks green: pinned actions, minimal
      token permissions, no dangerous triggers, signed releases (`*.intoto.jsonl`).
      Findings show under _Security → Code scanning_.
- [ ] A change to how the project is built, tested, released or how reports are handled
      keeps the OpenSSF Best Practices answers true
      (https://www.bestpractices.dev/projects/17652, passing): update them there too.
- [ ] Known gap: the toolchain (pioarduino platform and packages) is fetched by URL
      without a hash check; a change there deserves a manual SHA-256 check.

## 9. Dependency security updates (Dependabot alerts, `uv.lock`, actions)

- [ ] Read every open advisory for the package, not just the alert being fixed: the
      "first patched version" can itself be hit by a later advisory. 2026-11:
      `virtualenv` 21.14.9 fixed the alerts at hand but was the version that
      introduced GHSA-cx6f-vjhg-g3cc (high); 21.14.13 was needed. List them with
      `gh api "repos/denzilrdz/esp32-s3-adblock/dependabot/alerts?state=open"` and
      the package's advisories on GitHub/OSV, then pick the lowest version clear of
      **all** of them.
- [ ] Prefer that version over the newest release (cooldown policy in
      `.github/dependabot.yml`), and change only the affected packages
      (`uv lock --upgrade-package <pkg>==<ver>`); run `pre-commit run --all-files` and
      a PlatformIO build with the new tools.
- [ ] Check whether the vulnerable thing also exists in the firmware: a `certifi`
      alert about a CA means checking ESP-IDF's bundle too
      (`strings .pio/build/esp32s3/firmware.bin | grep '<CA name>'`); dev-tool
      updates alone need no release.
- [ ] An open Dependabot PR for the same package: fold it into the commit (it closes
      itself once `main` has the version) or merge it, not both.

## Quick scans

```bash
git grep -nE 'setInsecure|strcpy|\bsprintf\(|VERIFY_NONE|skip_common_name' -- src lib  # nothing
git grep -nE 'innerHTML *=' src/web  # must print nothing
git grep -nE '\bs\.on\(|onNotFound\(' src/web/dashboard.cpp  # must print nothing (BoundedRoute)
tools/lint.sh
```

Report findings with file:line and a concrete failure scenario. Fix or explicitly
accept each one before committing.
