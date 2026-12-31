---
name: blocklist
description: Blocklist format, building and updating. Use when changing the hash/index format, tools/build_blocklist.py, the three published lists (tools/site_lists.py, lists.json), the 02:00 local-time auto-update (scheduler, ETag, validation, atomic swap), custom block/allow rules, or when a list fails to load or update.
---

# Blocklist

Design: [ARCHITECTURE.md §6](../../../docs/ARCHITECTURE.md).

## Format v2 (`/blocklist.bin` on LittleFS)

- **Hash:** FNV-1a 64 of the lowercase name (no trailing dot), **low 48 bits**.
  The top 16 of those bits are the bucket; the low 32 bits are the stored suffix.
- **Header (32 bytes, LE):**

  | Bytes | Field                 |
  | ----- | --------------------- |
  | 0–3   | magic `ADBL`          |
  | 4     | version 2             |
  | 5     | hash_bits 48          |
  | 6     | prefix_bits 16        |
  | 7     | flags 0               |
  | 8–11  | count N               |
  | 12–15 | CRC-32 of the payload |
  | 16–23 | build time (unix s)   |
  | 24–31 | reserved 0            |

- **Payload:** `uint32 bucket_start[65537]` (monotonic, last == N), then
  `uint32 suffix[N]`, sorted within each bucket.
- **Matching:** the name and each parent down to two labels (never the bare TLD).
  No `www.` stripping.
- Upstream's headerless 40-bit format is **not** supported (48-bit hashes can't be
  derived from it).
- **Rule:** the C++ (`lib/core/blocklist/hash.h`, `format.cpp`) and Python
  (`tools/build_blocklist.py`) must agree. A test checks golden hashes on both
  sides; change them together.

## Build a list

```bash
python3 tools/build_blocklist.py out.bin                             # default sources
python3 tools/build_blocklist.py out.bin hosts.txt https://...      # custom sources
python3 tools/build_blocklist.py --previous old.bin out.bin          # refuse a size jump
python3 tools/site_lists.py out/ --rebuild                          # the three published lists + lists.json
python3 -m unittest discover -s tools -p 'test_*.py'
```

- Inputs: hosts files, plain domain lists, AdGuard `||d^` / `@@||d^`.
- Regex, `$modifiers` and cosmetic rules are skipped and counted.
- A missing source fails the build (`--allow-missing` to override).
- Safety (audit 2026-11; the firmware blocks every subdomain of a listed name):
  - entries that are, or are parents of, a `PROTECTED` name (update site, GitHub,
    Cloudflare/Quad9 DNS, NTP, big shared hosting) are dropped with a GitHub
    `::warning::`. **Extend `PROTECTED` when the firmware starts depending on a new
    host**; `test_protected_set_covers_the_device_dependencies` checks the current
    ones against `config.cpp` and `dashboard.cpp`;
  - bare TLDs and the common second-level public suffixes in `PUBLIC_SUFFIXES`
    (`co.uk`, `com.au`) are dropped. An explicit set, not a pattern: lists block
    abused free-subdomain hosts on purpose (`co.cc`, `co.nf`);
  - more than `MAX_ENTRIES` (900k, = `blocklist::kMaxListEntries`) fails;
  - `--previous` (the daily workflow passes the published list) fails on fewer than
    half or more than double its entries: a truncated or tampered source keeps the
    old list.
- **Three published lists** (`LISTS` in `tools/site_lists.py`): `light` = `blocklist.bin`
  (content as ever: every board uses it), `balanced` = + Hagezi Pro, `strong` = + Pro++ and the
  small threat feed (TIF mini). Rules:
  - file names and ids never change (boards store the URL, the dashboard knows the ids);
  - each list has all sources of the one before. Hagezi's tiers aren't supersets: they drop
    names found through a CNAME, which this firmware checks since 1.0.0 if `cname` is on;
  - only the two new ones leave out names a listed parent covers;
  - all checks above apply per list, plus `KEEP_WORKING` (messaging, shops, banks, sign-in,
    video, updates) and at least 50,000 names. Each source is downloaded once per run;
  - **a source needs at least `MIN_NAMES`**, about half of what it had in Dec 2026: a moved file
    often leaves a stub with HTTP 200. If one really shrinks that far, lower its number;
  - **Hagezi's lists come from the project's GitLab mirror**, and from its Codeberg mirror if
    that one fails, is too short or is old (`addresses()`, `check_copy()` in
    `build_blocklist.py`; a `::warning::` says so). Its GitHub account answers 404 since 31 Dec
    2026: don't use that address again even if it answers, as the name could get another owner,
    nor jsDelivr (stopped in July 2026). That old copy of the repository's README names both
    mirrors as the project's own. A copy counts as failed if it is older than 7 days, has no
    date or one in the future, or has fewer names than its header says. StevenBlack has no
    second address: its own mirror (`sbc.io`) has no HTTPS. The time limits hold for both
    addresses together. Codeberg answers within a second or two or not at all, so it gets tries
    of 10 s until the time is up;
  - a list that really halves or doubles is refused every day until someone runs Actions →
    blocklist → Run workflow with that list as `accept-size-jump` (skips that comparison only).
    If the default is among them, accept it first: without it nothing is deployed;
  - a failing extra list keeps its published version with a `::warning::`. It is left out of the
    site and `lists.json` if there is none (404), or if Pages sends the same damaged file (it
    starts with `ADBL`) twice. If its version is 3 days old or missing, the job
    `lists-current` turns the run red after the deploy;
  - a failing default fails the run and nothing is deployed. So does an outage that hides whether
    Pages has an extra (its boards would get a 404), or an answer with status 200 that is no list while the extra can't be built,
    and, in a release or manual deploy, a damaged extra;
  - the default list is built first; the sources of the others get 4 minutes together;
  - a new source needs its licence in `installer/lists-license.txt` (a test checks the URLs) and
    a number in `MIN_NAMES`. The GPL's full text (`installer/gpl-3.0.txt`) goes on the site too.
- **Data volume** (Pages: soft limit 100 GB a month; sizes of Dec 2026, one full download per
  board per day): 1,000 boards need 30 GB (Light), 39 GB (Balanced) or 56 GB (Strong) a month.
- CI rebuilds the lists daily (18:30 UTC = 00:00 IST, 2 h before the boards'
  02:00 update; scheduled runs can start late) and publishes it on GitHub Pages at
  `https://denzilrdz.github.io/esp32-s3-adblock/blocklist.bin` (the firmware's
  `DEFAULT_BLOCKLIST_URL`): `blocklist.yml` calls `pages.yml` with
  `rebuild-blocklist: true`, whose unprivileged `blocklist` job runs
  `tools/site_lists.py lists --rebuild`. A list whose payload matches the published one
  keeps its bytes (the compare skips the build-time header bytes 16–23). If that is true
  of all three and of `lists.json`, nothing is deployed, so the ETags stay and boards skip the download.
- **Every Pages deploy replaces the whole site**, so release.yml and a manual
  pages.yml run carry the published lists over (`tools/site_lists.py` without
  `--rebuild`), read inside the job that holds `pages-deploy` (a list read before
  waiting could be older than one deployed meanwhile). A new workflow that deploys
  Pages must do the same, or boards get 404. The frozen release asset stands in only
  while Pages answers 404, and a rebuild is "unchanged" only against the Pages copy.
  Pages' ETag is mtime-size and the mtime is that of the deploy, so any deploy makes boards
  fetch the same list once more.
- Not a release asset any more: the repo's releases are **immutable**, so
  `gh release upload --clobber` fails ("Cannot delete asset from an immutable
  release"). The old `blocklist` release stays frozen at the 2026-12-07 list; the
  firmware treats its URL (`config::kLegacyBlocklistUrl`) as the default, and stores
  no URL for the default (NVS key erased) so a future move takes boards along.
- GitHub disables scheduled workflows after 60 days without repository activity:
  if `blocklist.bin`'s `Last-Modified` on Pages stops moving, re-enable the workflow
  in the Actions tab.

## Daily update (maintenance task)

Code: `lib/core/sched/daily_scheduler.*`, `lib/core/update/updater.*`, wired up in
`src/app/blocklist_manager.*` (PSRAM/file index install, custom rules, NVS settings
`bl_url`, `bl_hour`, `bl_min`, `bl_etag`, `bl_src`, `bl_from`, `sch_last`). HTTPS client:
`src/platform/esp_http.*` (esp_http_client + CA bundle, manual redirects, ETag).

The custom sets are made by `RuleStore::publish()` whenever a rule changes, and when an allow
rule with an end (`rules/timed_allow.*`, ARCHITECTURE.md §6.1) starts. When one is over, its hash
is taken out of the published set. Both run in the Wi-Fi supervisor task: `loop()` stands still
during a download.

1. Wait for NTP sync (and a plausible year). Timezone from config (POSIX TZ, default `UTC0`).
2. Due when local time ≥ 02:00 + jitter (0–10 min) and the last success date ≠
   today (stored in NVS: no double runs across reboots).
3. GET with `If-None-Match: <stored ETag>`. 304 → "unchanged", done.
   Before the request, `reclaimSpace()` removes stale temp files and the unneeded one of
   live/`.old` (both can stay after a failed install; three large lists don't fit). It
   never deletes a copy unless the other validated (exception: both damaged, then `.old`
   goes), nor anything after a read error (`kIoError`). Uploads call it through `beginUpload()`, under the update lock.
4. Stream 200 → `/blocklist.tmp`, resetting the watchdog per chunk. Check free space
   first.
5. Validate: magic/version/bits, size formula, N ≤ max, N ≥ min (1000), CRC, bucket
   monotonicity, suffix order. Any failure → delete tmp, keep the old list.
6. Swap: `prepareSwap()` (a file-backed bridge index releases the open file), live → `.old`,
   tmp → live, delete `.old`; any rename failure reinstalls the live list. Then
   `BlocklistManager::install()` loads the file into a new PSRAM buffer and
   `IndexHolder::publish()` swaps it in (readers never lock; the old index is freed
   once its reader count is zero). If PSRAM can't hold both, it bridges through a
   file-backed index. If the new list still doesn't fit (from about 550k names on), it stays
   there until a restart: `blocklist_on_flash` in `/api/health`, not `blocklist_empty`.
7. Failure → retry hourly, max 6 times, then wait for the next 02:00. Also for a
   requested run ("Update now", new URL) on a day that already succeeded.
8. ETag in NVS (`bl_etag`), last result/time in NVS (`bl_res`, `bl_at`); entry
   count and build date come from the loaded list. All shown on the dashboard.
   Only `https://` URLs are accepted, for the request and every redirect.

Boot recovery: valid live → use it; else valid `.old` → restore it; else empty
list + immediate download (an unreadable `.old` stays: it may be the only list).

When changing any file step: `test_every_power_cut_leaves_a_recoverable_list` cuts the
power after each create, remove and rename (`MemFileSystem::onChange`).

**Uploaded list:** `lib/core/update/list_source.*` (`bl_src`). After an upload nothing is
scheduled until "Update now" or a different URL. Every new way to start a download goes
through `BlocklistManager::requestUpdate()`, never straight to the scheduler. Event table,
request/upload order and power loss: ARCHITECTURE.md §6.3. Which URL the loaded list came from
(`blocklist.from` in `/api/stats`): `list_origin.*`, tied to the list's CRC.

## Tests to keep green (`test/test_blocklist`, `test_scheduler`, `test_updater`, `test_list_source`)

- **Parent matching:** `ads.example.com` blocks `x.ads.example.com`, not
  `example.com`.
- **Collisions:** forged equal hashes resolve consistently; the allowlist overrides.
- **Corrupt download:** bad magic, CRC, truncation, unsorted data, oversize → old
  list stays.
- **Scheduler:** 02:00 trigger, reboot after a run, retry after failure, no run
  before time sync.
- **ETag:** 304 path, and a changed ETag downloads.

## Troubleshooting

- The list never updates and the card says "Uploaded list" → someone uploaded one:
  _Update now_ goes back to the URL.
- Dashboard says `invalid list: crc mismatch` / `download truncated` → network
  problem or a wrong file at the URL; the old list stays. `bad magic` → not a v2
  file (e.g. an HTML error page or an old 40-bit list).
- `0 domains` after boot → no valid list and no `.old` file; it downloads as soon as
  the clock syncs. Or _Update now_ / upload a file on the dashboard.
- `too many entries` → the limit is 900k entries (`blocklist::kMaxListEntries`,
  `MAX_ENTRIES` in `tools/build_blocklist.py`): the live list and a download's temp
  file must both fit in LittleFS (`test_two_largest_lists_fit_in_flash`). At the old
  1M cap a big list installed once and every later update failed "not enough flash".
