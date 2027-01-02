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

0. **Signing keys** are set (below): `python3 tools/firmware_signature.py keys`. The first time the owner has to
   do that part; without it the workflow stops before it publishes anything.
1. **Checks** on `main`: `pio test -e native`, `tools/lint.sh`, `tools/format.sh --check`, the tool
   tests, `pio run -e esp32s3`.
2. **Update test** from the last release on a board (skill `board-test`), on a test board or after its
   backup steps: export the settings first. **Never on a board whose Wi-Fi or password comes from
   `src/secrets.h`:** without that Wi-Fi, DNS is down and an open setup network is up; without that
   password, the owner is locked out. Flash the last release's
   `firmware-esp32s3-vX.Y.Z.bin`, set rules, a ban, a rewrite and settings, then upload the candidate
   (`tools/board_update.py … --unsigned`, the same upload the dashboard does; it has no signature yet). Everything must still be there, without
   a new login password or Wi-Fi setup. Then back to the last release and forward again, and restore
   the board.
3. On a branch `release/vX.Y.Z`: `FW_VERSION` in `platformio.ini` (`[esp32_base]`; the workflow fails if
   tag and version differ), and `CHANGELOG.md`: the `[Unreleased]` items under
   `## [X.Y.Z] - YYYY-MM-DD`, an empty `[Unreleased]`, the compare links at the bottom. No
   `<!--` comment may be left in the section. The section becomes the release notes (the workflow
   fails without it) and _What's new_ in the dashboard (`tools/make_changes_json.py`: paragraphs, one level of
   bullets, `###`, bold; links lose their address): start it with what users have to do, as the ones before.
4. Commit `chore(release): vX.Y.Z` (signed). **Ask the user before pushing**, open a PR with that title.
   If the release changes the lists, disable the daily build before the push (ask first): `gh workflow disable blocklist.yml`.
   Its scheduled runs can start hours late (30 Dec 2026: 23:53 UTC instead of 18:30), also in the middle of a release.
   After CI the user (or Claude, if asked) squash-merges it.
5. **New files on the Pages site** (a new list in `LISTS`, `tools/site_lists.py`)? The tag's deploy only
   carries over what Pages already has. After asking, run `gh workflow enable blocklist.yml` if it
   was disabled in step 4, then `gh workflow run blocklist.yml` on the merged
   `main`, wait for the end (`gh run watch <id>`), then check `lists.json` on the site; else
   the new addresses give 404 until the next daily run. This deploys the texts of `main` too (see below).
   Is only the job `check-names` red? Then the public names of "Is it working?" don't resolve; it says
   nothing about the lists.
6. `git switch main && git pull --ff-only`; check that `git log -1` is the release merge. Tag it (signed,
   annotated): `git tag -s vX.Y.Z -m "vX.Y.Z"`, check with `git tag -v vX.Y.Z`.
7. **Ask the user before pushing the tag**: `git push origin vX.Y.Z` (this one tag, never `--tags`)
   starts `release.yml` and can't be taken back: published releases are immutable, and boards offer
   the update within minutes of step 8.
8. **The owner approves the signing.** The run stops at `sign` and waits: open it on GitHub, _Review deployments_, check that
   tag and commit are the ones from step 6, tick `release-signing`, _Approve and deploy_. Claude never approves. Then watch it
   (`gh run watch <id>`) to the end. A re-run of `sign` asks again.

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
- `sign`: waits for the owner's approval (environment `release-signing`), then adds the signature to the
  firmware. The only job that sees the private key.
- `release`: checks the signature with the keys of this tag and of every earlier release from `min-update-from` on. Then it
  attaches `firmware-esp32s3-vX.Y.Z.bin`, `factory-…bin` (flash at 0x0), `firmware-…elf` (crash
  decoding), `SHA256SUMS` and the signed provenance bundle `…intoto.jsonl` to a draft, then publishes it.
- `installer`, only if both worked: assembles the Pages site with `tools/build_site.sh` (web installer,
  demo, `update.json`, `firmware-esp32s3.bin`), adds the published blocklists
  (`tools/site_lists.py`) and deploys. From then on dashboards offer the version. It needs the
  `github-pages` environment to allow tags `v*` (repo settings; set since 2026-10-15).

## When something fails

- `sign` failed: nothing is published. No secret: do "The first time" below, then
  `gh run rerun <id> --failed`.
- `release` failed at "Check the signature …": nothing is published. The message says which boards wouldn't accept
  the file. Usually the secret isn't the key that belongs to `signing/main.pub.pem`: set it again and rerun **all**
  jobs (`gh run rerun <id>`), as the file must be signed again. If a tag that never became a release is in the way, delete that tag (ask first; a tag ruleset must be off for that moment).
- `release` failed: nothing is on Pages, no board is offered anything.
- `release` failed at "Create release": look at the Releases page first. Only a draft there: delete it (ask first;
  `gh release delete vX.Y.Z`, without `--cleanup-tag`), then `gh run rerun <id> --failed`. Already published: don't
  rerun `release`, it can't create the release twice; `gh workflow run pages.yml` publishes the site.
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

## Signing keys

What is signed and what boards check: ARCHITECTURE.md §9, Signed updates. **All of this is done by the owner,
by hand.** Claude never makes, asks for, reads or stores a private key or its passphrase, and changes nothing in the
repository's settings.

**The first time**, before the last board tests of 1.0.0: a build with `NOT SET` accepts everything, so testing it
says nothing about what is released. Never tag 1.0.0 with other keys than those that stay: every board with 1.0.0 only
knows these two.

1. On GitHub: _Settings → Environments → New environment_ `release-signing`. _Required reviewers_: the owner;
   leave _Prevent self-review_ off, or nobody can approve. _Deployment branches and tags → Selected_: add the tag rule
   `v*`, and no branch.
2. Recommended: _Settings → Rules → Rulesets → New tag ruleset_ for `v*` with _Restrict updates_ and _Restrict deletions_, so
   that nobody can point the tag of a release to another commit or delete it. (To delete a tag that never
   became a release, switch it off for that moment.)
3. `tools/make_signing_keys.sh`: asks for a passphrase (at least 5 random words) for each of the two keys and writes the
   public ones into `signing/`.
4. Run the line it prints (`k=$(openssl …) && … gh secret set …`). Then check where the secret is:
   `gh secret list --env release-signing` shows `FIRMWARE_SIGNING_KEY`, and `gh secret list` (the repository's own) does
   **not**: there every workflow could read it. If it does: `gh secret delete FIRMWARE_SIGNING_KEY`.
5. Store both files and passphrases as the script says; the spare neither on this computer nor on GitHub.
6. Commit `signing/*.pub.pem` locally, on the branch of the release: no PR of its own, as nothing of 1.0.0 is pushed before
   the release day.
7. Final build and board tests with these keys. Then the release day: push, PR, merge, tag, approve (step 8 above), release notes.

**The main key is lost or may be known to somebody else:** put the spare's file back into the folder, `tools/make_signing_keys.sh --rotate`,
run the line it prints, commit `signing/`, release. All boards accept it: they know the spare. If the key leaked, release soon:
until a board is updated it also accepts files signed with the leaked key. **The spare is lost:** `--new-spare`, commit, release.

**A second rotation** (the key that was the first spare is gone too). Boards with a release from before the first rotation know
neither key, so the check in `release` stops the workflow. Then:

1. Find the first release whose `signing/` has the new main key: `git show vX.Y.Z:signing/spare.pub.pem`. It is signed with
   a key that all earlier boards know. Say it is 1.3.0.
2. Write `1.3.0` into `installer/min-update-from`. Dashboards older than that no longer offer the new version and refer to the release notes.
3. Say under **Changed**: "From a version before 1.3.0: download `firmware-esp32s3-v1.3.0.bin` from its release page, install it
   under _Settings → Update → Use a file_, then update as usual. No USB cable needed." That file has a valid signature for them, so no warning appears.

**A third rotation** and later ones make that a chain, as each release is only known to boards with the one before. Say the
second rotation was released as 1.6.0: `min-update-from` is `1.6.0`, and the notes say "From before 1.3.0: install 1.3.0
from its file, then 1.6.0 from its file, then update as usual. From 1.3.0 up to 1.6.0: only 1.6.0 first." Which releases accept
a file: `python3 tools/firmware_signature.py check <file> <vX.Y.Z> --older 0.0.0`, in a checkout of that file's tag (`<vX.Y.Z>`)
with all tags fetched. If one doesn't, it names the first; go up with `--older` from there.

**Rotate only once per release.** A key that no release has had is unknown to all boards. The script compares with the last tag
and asks for a "yes" if the new main key isn't in it.

**Going back to a release from before a rotation:** boards with the new keys no longer know the retired one, so the genuine older
file looks changed or signed by somebody else. Take it from its release page, check it with
`gh attestation verify <file> -R denzilrdz/esp32-s3-adblock`, then confirm the question on the page, or
`tools/board_update.py … --other-key`. Never `--unsigned`: that is for files without a signature.

**Both keys are lost at once:** no board in use accepts a new signature. `--none`, then `tools/make_signing_keys.sh`; `min-update-from` is
the new version; the notes ask everybody to install the file by hand and to confirm that it isn't signed for their version.
