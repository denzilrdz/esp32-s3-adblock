---
name: release
description: Cut a release. Use when bumping the firmware version, updating CHANGELOG.md, creating a signed version tag, or checking what the release GitHub Actions workflow builds and publishes (binaries, SHA256SUMS, web installer).
disable-model-invocation: true
---

# Release

Semantic versioning: MAJOR (breaking: partition table, blocklist format, settings
schema), MINOR (features), PATCH (fixes).

## Steps

1. `main` is green locally: `pio test -e native`, `tools/lint.sh`,
   `tools/format.sh --check`, and `pio run -e esp32s3`.
2. Bump `FW_VERSION` in `platformio.ini` (`[esp32_base]` build_flags,
   `-DFW_VERSION=\"X.Y.Z\"`). It shows in the boot log, `/api/stats` and the dashboard.
   The release workflow fails if the tag and `FW_VERSION` differ.
3. `CHANGELOG.md` (Keep a Changelog): move `[Unreleased]` items under
   `## [X.Y.Z] - YYYY-MM-DD`, leave an empty `[Unreleased]`, update the compare links
   at the bottom. The workflow uses this section as the release notes (it fails if
   the section is missing).
4. Partition table / blocklist format / settings schema changed? Say so under
   **Changed** ("requires USB flash", "requires a new blocklist") and bump MAJOR.
   **Dashboard updates skip versions** (a board jumps straight to the latest), so:
   - Settings and stored data must stay readable from _any_ older release, and every
     migration must run from any older version, never relying on an in-between
     release having run first.
   - A release that can't be installed over the air from older versions (new
     partition table, a migration older data can't take) raises
     `installer/min-update-from` to the oldest version that _can_ (often the release
     itself). Dashboards from v0.1.3 on then say "needs a USB install" instead of
     offering it. **v0.1.2 dashboards predate this field and would still offer it**:
     if that ever matters, also stop publishing `update.json` for one release or
     warn in the release notes.
   - A future change to `update.json` that old dashboards can't read safely bumps
     `SCHEMA` in `tools/make_update_json.py`; dashboards refuse unknown schemas.
5. On a branch `release/vX.Y.Z`, commit `chore(release): vX.Y.Z` (signed). **Ask the
   user before pushing**, then push and open a PR titled `chore(release): vX.Y.Z`
   (`main` takes no direct pushes). After CI passes, the user (or Claude, if asked)
   squash-merges it.
6. `git switch main && git pull --ff-only`; check `git log -1` is the release merge
   and `FW_VERSION` matches. Tag that commit (signed, annotated):
   `git tag -s vX.Y.Z -m "vX.Y.Z"`; check with `git tag -v vX.Y.Z`.
7. **Ask the user before pushing the tag**: `git push origin vX.Y.Z` (tags are not
   covered by the branch ruleset; the tag push starts `release.yml`).

## What `.github/workflows/release.yml` does on a `v*` tag

- Builds `esp32s3` (tools from `uv.lock`, placeholder `secrets.h`).
- Attaches `firmware-esp32s3-vX.Y.Z.bin`, `factory-esp32s3-vX.Y.Z.bin` (flash at 0x0),
  `firmware-esp32s3-vX.Y.Z.elf` (for crash decoding) and `SHA256SUMS` to the release.
- Creates Sigstore build-provenance attestations for every `.bin`. Users verify a
  download with `gh attestation verify factory-esp32s3-vX.Y.Z.bin -R denzilrdz/esp32-s3-adblock`.
  The signed bundle is attached as `firmware-esp32s3-vX.Y.Z.intoto.jsonl` (OpenSSF
  Scorecard "Signed-Releases" looks for it).
- Creates the release as a draft with every file, then publishes it: immutable
  releases are on, so a published release's files can't be changed or added later.
- Uses no caches (a poisoned cache can't reach release artifacts) and never cancels
  an in-progress release.
- Publishes the dashboard update files to Pages: `firmware-esp32s3.bin` and
  `update.json` (`tools/make_update_json.py`: version, size, SHA-256, release link).
  Every board with the update check sees the new release as soon as Pages deploys.
- The `installer` job (Pages) `needs: [firmware, release]`: if the release job fails
  (no CHANGELOG section, attestation error), nothing reaches Pages and no dashboard
  is offered a build without a release behind it.
- Deploys the browser installer to GitHub Pages: `installer/index.html` +
  `manifest.json` (ESP32-S3) + esp-web-tools vendored from the npm tarball
  pinned in `installer/esp-web-tools.lock` (SHA-512 checked). Needs Pages set to
  "GitHub Actions" in the repo settings, and the `github-pages` environment must
  allow tags `v*` (Settings → Environments → github-pages → deployment branches and
  tags). GitHub creates it allowing only `main`, and then the `installer` job fails
  with "Tag ... is not allowed to deploy to github-pages". Fixed for this repo on
  2026-10-15; after changing it, re-run only the failed job (`gh run rerun <id> --failed`).
- `installer` job failed with the release already published (GitHub Pages error, "try
  again later")? Re-run the failed job. If that fails too, or the tag is v0.10.0 or older
  (its workflow can't deploy on a re-run), run `gh workflow run pages.yml`: it publishes
  the latest release. Until then dashboards are still offered the previous version.

- Page-only changes (installer/ text, preview image) don't need a release: run
  `gh workflow run pages.yml` (Actions -> pages). It rebuilds the site with
  `tools/build_site.sh` (same script as the release) from `installer/` on main plus the
  latest release's binaries, after checking their SHA256SUMS and attestations (signer
  `release.yml`, source ref the release tag), that release's
  `installer/min-update-from`, and that release's `tools/make_update_json.py`. Both deploys share the `pages-deploy`
  concurrency group.

## After the release

- Check the live installer: `https://denzilrdz.github.io/esp32-s3-adblock/` and its
  `manifest.json` (version must match the tag), and `update.json` (same version; its
  `size` matches `firmware-esp32s3.bin`). Then open the dashboard on a board: the update
  check runs on load and should offer the new version.
- Check downloads: `gh release download vX.Y.Z`, `shasum -a 256 -c SHA256SUMS`,
  `gh attestation verify factory-esp32s3-vX.Y.Z.bin -R denzilrdz/esp32-s3-adblock`.

Firmware images are not signed yet (ARCHITECTURE.md §15).
