#!/usr/bin/env bash
# Write the default blocklist that the Pages site serves as blocklist.bin (the firmware's
# DEFAULT_BLOCKLIST_URL) to <out.bin>.
#
#   tools/site_blocklist.sh <out.bin> [--rebuild]
#
# Every Pages deploy replaces the whole site, so each one carries the list along:
#   - without --rebuild (release.yml, manual pages.yml): the published list, unchanged;
#   - with --rebuild (daily, blocklist.yml -> pages.yml): a fresh list from
#     tools/build_blocklist.py, checked against the published one.
# "Published" is the list on Pages, or before the first such deploy the old 'blocklist'
# release asset (immutable since Dec 2026, so it can no longer be updated in place).
# Writes changed=true|false to $GITHUB_OUTPUT (false: the rebuilt list matches the
# published one, whose bytes are then kept, so there is nothing to deploy).
set -euo pipefail

if [ $# -lt 1 ] || [ $# -gt 2 ] || { [ $# -eq 2 ] && [ "$2" != --rebuild ]; }; then
  echo "usage: $0 <out.bin> [--rebuild]" >&2
  exit 2
fi
out="$1"
rebuild="${2:-}"
root="$(cd "$(dirname "$0")/.." && pwd)"
repo="${GITHUB_REPOSITORY:-denzilrdz/esp32-s3-adblock}"
owner="$(printf '%s' "${repo%%/*}" | tr '[:upper:]' '[:lower:]')"
sources=(
  "https://${owner}.github.io/${repo#*/}/blocklist.bin"
  "https://github.com/${repo}/releases/download/blocklist/blocklist.bin"
)
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT

# A format-v2 list the firmware takes: magic, whole 32-bit entries, more than 50k of
# them (catches a silently shrunk list), and small enough to sit next to a download
# temp file on the S3.
check() {
  local size
  size=$(wc -c <"$1" | tr -d ' ')
  [ "$(head -c 4 "$1")" = ADBL ] &&
    [ $(((size - 32 - 4 * 65537) % 4)) -eq 0 ] &&
    [ "$size" -gt $((32 + 4 * 65537 + 4 * 50000)) ] &&
    [ "$size" -lt 3900000 ]
}

published=""
for url in "${sources[@]}"; do
  if curl -fsSL --retry 3 --max-time 120 "$url" -o "$tmp/published.bin" && check "$tmp/published.bin"; then
    published="$tmp/published.bin"
    echo "published list: $url ($(wc -c <"$published" | tr -d ' ') bytes)"
    break
  fi
  echo "no usable list at $url" >&2
done

changed=true
if [ -z "$rebuild" ]; then
  [ -n "$published" ] || {
    echo "no published blocklist to carry over" >&2
    exit 1
  }
  cp "$published" "$out"
else
  prev=()
  [ -n "$published" ] && prev=(--previous "$published")
  # Fails if a source is unreachable, the list exceeds the firmware's limit, or its size
  # moved by more than half against the published one (truncated or tampered source).
  python3 "$root/tools/build_blocklist.py" ${prev[@]+"${prev[@]}"} "$tmp/new.bin"
  check "$tmp/new.bin" || {
    echo "built list fails the sanity checks" >&2
    exit 1
  }
  # Same list as the published one: keep its bytes, so there is nothing to deploy and
  # boards skip the download. Bytes 16-23 hold the build time; count and CRC (8-15)
  # follow from the payload, which is compared in full, so skip the first 24 bytes.
  if [ -n "$published" ] && cmp -s -i 24 "$tmp/new.bin" "$published"; then
    echo "blocklist unchanged"
    changed=false
    cp "$published" "$out"
  else
    cp "$tmp/new.bin" "$out"
  fi
fi
echo "changed=$changed" >>"${GITHUB_OUTPUT:-/dev/null}"
entries=$((($(wc -c <"$out" | tr -d ' ') - 32 - 4 * 65537) / 4))
echo "blocklist: $entries entries -> $out (changed=$changed)"
