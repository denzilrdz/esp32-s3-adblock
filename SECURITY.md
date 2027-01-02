# Security policy

This device sits in the path of every DNS query on your network and accepts firmware
and blocklist updates, so security reports are very welcome.

## Supported versions

Only the latest release (and `main`) receives security fixes.

## Reporting a vulnerability

**Please do not open a public issue for security problems.**

- Email **hi@denzilrodrigues.dev** with the subject `esp32-s3-adblock security`, or
- use GitHub's private reporting: _Security → Report a vulnerability_ on this repository.

Include the affected version or commit, the board, steps to
reproduce, and the impact you expect. You'll get an acknowledgement within 7 days; a
fix or a plan should follow within 30 days for confirmed issues. Credit is given in
the release notes unless you prefer otherwise.

## Scope and known limits

In scope: the firmware (DNS parsing, upstream DoT/DoH handling, blocklist download and
validation, dashboard/REST API, OTA), the blocklist builder and the CI workflows.

Known, documented limits (see [docs/ARCHITECTURE.md §9](docs/ARCHITECTURE.md)):

- The dashboard is plain HTTP (login form with a session cookie, or Basic Auth for
  scripts): anyone who can sniff your LAN can read the password and the session
  cookie. It is a LAN trust-boundary control, not encryption.
- The Wi-Fi setup access point is open during provisioning.
- The health endpoint (`/api/health`, for uptime monitors) is visible to everyone on
  the LAN: firmware version, build commit and coarse health. Every other `/api` route with data
  needs the login, with three exceptions, all off by default: a read-only key opens
  `/api/summary` and `/metrics` (totals only), a pause key opens `/api/pause` (pause ad blocking for up to 24 hours, end
  that, and see whether it is on), and a second blocker gets an encrypted copy of the
  settings, rules, devices and profiles with its pairing key. The help page (`/help`), if switched on, works
  without a login.
- Blocklists are integrity-checked (CRC) and fetched over verified HTTPS only; they are
  not signed.
- From 1.0.0 on the device checks that an update from the dashboard is signed with this project's key,
  so a changed download or update site can't install anything. Not covered: somebody who controls the
  project's GitHub account or its release workflow, the web installer and USB, ArduinoOTA (`OTA_PASS`), a person with
  the dashboard password (a file without a signature can be installed after a warning), and the
  update from an older version to 1.0.0 itself.
- TLS certificates (upstream DNS, blocklist download) are checked against the CA bundle
  and the server name. The prebuilt mbedTLS is built without `MBEDTLS_HAVE_TIME_DATE`,
  so validity dates are checked by our own code for upstream DNS (DoT and DoH), and only
  once the clock is synced; the blocklist download doesn't check them. An expired or
  not-yet-valid certificate from a trusted CA could be accepted there.
- The firmware is built with the community pioarduino PlatformIO platform
  (Arduino-ESP32 3.3.12 / ESP-IDF 5.5.5), pinned to one release. Security fixes in
  ESP-IDF reach the device only when that pin is bumped.

## How the code is checked

Every change runs the native unit tests under AddressSanitizer and UBSan, clang-tidy
and a workflow audit (zizmor). The parsers of untrusted input (DNS queries and answers,
DoT/DoH framing, blocklist, settings and rule files, the signature of an update) are fuzzed with libFuzzer weekly and
on pull requests that change them ([fuzz/](fuzz/), `tools/fuzz.sh`). CodeQL scans the code and the
[OpenSSF Scorecard](https://scorecard.dev/viewer/?uri=github.com/denzilrdz/esp32-s3-adblock)
tracks the project's security practices; the project holds the
[OpenSSF Best Practices passing badge](https://www.bestpractices.dev/projects/17652). Release files come with SHA-256 checksums and
signed build-provenance attestations
(`gh attestation verify <file> -R denzilrdz/esp32-s3-adblock`).

Certificate date checks for the blocklist download are planned
([docs/ARCHITECTURE.md §15](docs/ARCHITECTURE.md#15-platform-notes-and-roadmap)).
