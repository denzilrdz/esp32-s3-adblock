---
name: release
description: Cut a release, from the last checks to the live update offer. Use when bumping the firmware version, writing its CHANGELOG section, tagging, or checking what the release workflow builds and publishes.
disable-model-invocation: true
---

# Release

**Ask the user before every push, every tag push and every `gh workflow run` or `gh run rerun`:** each of
them changes something public. A yes covers that one step.

Semantic versioning: MAJOR (breaking: partition table, blocklist format, settings schema), MINOR
(features), PATCH (fixes). 1.0.0 is the exception: the first stable release, from 0.10.0, with
nothing that breaks an update.

## Can every board install it?

Dashboard updates skip versions: a board jumps from whatever it runs to the latest. So:

- Settings and stored data must stay readable from _any_ older release, and every migration must run
  from any older version, never relying on a release in between.
- A release that older versions can't install over the air (new partition table, a migration
  older data can't take) raises `installer/min-update-from` to the oldest version that _can_, often
  the release itself, and says so under **Changed** ("requires USB flash"). Dashboards from v0.1.3 on
  then say "needs a USB install". v0.1.2 predates the field and would still offer it.
- A change to `update.json` that old dashboards can't read safely bumps `SCHEMA` in
  `tools/make_update_json.py`; dashboards refuse a schema they don't know.
- Check instead of assuming: `git diff vLAST -- partitions_16MB.csv`, `kSchemaVersion` in
  `lib/core/config/config.cpp`, `kFormatVersion` in `lib/core/blocklist/format.h`, new NVS keys and files.

## Steps

1. **Checks** on `main`: `pio test -e native`, `tools/lint.sh`, `tools/format.sh --check`, the tool
   tests, `pio run -e esp32s3`.
2. **Update test** from the last release on a board (skill `board-test`), on a test board or after its
   backup steps: export the settings first. **Never on a board whose Wi-Fi or password comes from
   `src/secrets.h`:** without that Wi-Fi, DNS is down and an open setup network is up; without that
   password, the owner is locked out. Flash the last release's
   `firmware-esp32s3-vX.Y.Z.bin`, set rules, a ban, a rewrite and settings, then upload the candidate
   (`tools/board_update.py`, the same upload the dashboard does). Everything must still be there, without
   a new login password or Wi-Fi setup. Then back to the last release and forward again, and restore
   the board.
3. On a branch `release/vX.Y.Z`: `FW_VERSION` in `platformio.ini` (`[esp32_base]`; the workflow fails if
   tag and version differ), and `CHANGELOG.md`: the `[Unreleased]` items under
   `## [X.Y.Z] - YYYY-MM-DD`, an empty `[Unreleased]`, the compare links at the bottom. No
   `<!--` comment may be left in the section. The section becomes the release notes (the workflow
   fails without it): start it with what users have to do, as the ones before.
4. Commit `chore(release): vX.Y.Z` (signed). **Ask the user before pushing**, open a PR with that title.
   After CI the user (or Claude, if asked) squash-merges it.
5. **New files on the Pages site** (a new list in `LISTS`, `tools/site_lists.py`)? The tag's deploy only
   carries over what Pages already has. After asking, run `gh workflow run blocklist.yml` on the merged
   `main`, wait for the end (`gh run watch <id>`), then check `lists.json` on the site; else
   the new addresses give 404 until the next daily run. This deploys the texts of `main` too (see below).
   Is only the job `check-names` red? Then the public names of "Is it working?" don't resolve; it says
   nothing about the lists.
6. `git switch main && git pull --ff-only`; check that `git log -1` is the release merge. Tag it (signed,
   annotated): `git tag -s vX.Y.Z -m "vX.Y.Z"`, check with `git tag -v vX.Y.Z`.
7. **Ask the user before pushing the tag**: `git push origin vX.Y.Z` (this one tag, never `--tags`)
   starts `release.yml` and can't be taken back: published releases are immutable, and boards offer
   the update within minutes. Watch it (`gh run watch <id>`) to the end.

Every Pages deploy, the daily one included, takes `installer/` and the dashboard demo from `main`, not from the
last release. So text about features that aren't released goes live with the first deploy after
the merge: tag soon after merging. Never upload a build of your own
anywhere: it contains `src/secrets.h`.

## 1.0.0 from 0.10.0

- `installer/min-update-from` stays `0.0.0`: partition table, settings schema (1) and blocklist format (2)
  are those of v0.10.0. Check again before tagging.
- Under **Security**, the setup fix. **Updating doesn't repair an affected board**, and most aren't affected:
  - v0.2.2 to v0.10.0 saved a network as open if the strongest one of that name was open when the board
    searched: a typed password was dropped, and after a tap in the list none was asked for. The board
    then joins any open network of that name.
  - The note starts with a check (does the dashboard open from the owner's own Wi-Fi with a password?),
    so that nobody resets a healthy board or logs in through a stranger's network. Repair: BOOT with
    v0.10.0 and a visible network, then update; else the web installer, which installs the new version.
- Under **Changed**: BOOT for 10 s now removes the dashboard password as well, and that setup ends with
  a press of BOOT (v0.10.0 cleared only Wi-Fi and static IP).
- What going back to v0.10.0 costs is in the README: names, permanent rewrites, bans by last address.
- Balanced and Strong lists are new on the site: step 5.

## What `release.yml` does on a `v*` tag

- `firmware`: builds `esp32s3` with the tools of `uv.lock`, a placeholder `secrets.h` and no caches.
- `release`: attaches `firmware-esp32s3-vX.Y.Z.bin`, `factory-…bin` (flash at 0x0), `firmware-…elf` (crash
  decoding), `SHA256SUMS` and the signed provenance bundle `…intoto.jsonl` to a draft, then publishes it.
- `installer`, only if both worked: assembles the Pages site with `tools/build_site.sh` (web installer,
  demo, `update.json`, `firmware-esp32s3.bin`), adds the published blocklists
  (`tools/site_lists.py`) and deploys. From then on dashboards offer the version. It needs the
  `github-pages` environment to allow tags `v*` (repo settings; set since 2026-10-15).

## When something fails

- `release` failed: nothing is on Pages, no board is offered anything.
- `installer` failed with the release already published: `gh run rerun <id> --failed`. If that fails too,
  or the tag is v0.10.0 or older (its workflow can't deploy on a re-run), `gh workflow run pages.yml`
  publishes the latest release. Until then dashboards offer the version before.
- It also fails if Pages doesn't hand out the lists (skill `blocklist`): wait and re-run.
- Page-only changes need no release: `gh workflow run pages.yml` deploys `installer/` from `main` with the
  latest release's verified binaries, its `installer/min-update-from` and its
  `tools/make_update_json.py`.

## After the release

- `https://denzilrdz.github.io/esp32-s3-adblock/`: `manifest.json` and `update.json` have the version,
  `size` matches `firmware-esp32s3.bin`, `lists.json` names every list.
- Open the dashboard on a board with the version before: it offers the new one. Install it from there.
- `gh release download vX.Y.Z`, `shasum -a 256 -c SHA256SUMS`,
  `gh attestation verify factory-esp32s3-vX.Y.Z.bin -R denzilrdz/esp32-s3-adblock`.

Firmware images are not signed yet (ARCHITECTURE.md §15).
