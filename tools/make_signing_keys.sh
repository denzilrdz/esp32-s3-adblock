#!/usr/bin/env bash
# Makes the keys that sign the firmware updates. Only for the owner of the repository (or of a
# fork), on their own computer. Nothing is uploaded: it prints what to do next.
#
#   tools/make_signing_keys.sh [folder]              the first two keys: main and spare
#   tools/make_signing_keys.sh --rotate [folder]     main is lost or leaked: spare becomes main,
#                                                    and a new spare is made
#   tools/make_signing_keys.sh --new-spare [folder]  spare is lost or leaked: only a new spare
#   tools/make_signing_keys.sh --none                a fork without keys: its builds accept any
#                                                    firmware, and its release workflow stops
#
# The private keys go into <folder> (default: ~/esp32-s3-adblock-keys), outside the repository,
# each protected with a passphrase that openssl asks for. Only the public keys go into signing/.
# Background: docs/ARCHITECTURE.md §9; steps: .claude/skills/release/SKILL.md, Signing keys.
set -euo pipefail
umask 077

root="$(cd "$(dirname "$0")/.." && pwd -P)"
pub="$root/signing"
mode=first
case "${1:-}" in
--rotate | --new-spare | --none)
  mode="${1#--}"
  shift
  ;;
-*)
  sed -n '2,17s/^# \{0,1\}//p' "$0"
  exit 2
  ;;
esac
[ $# -le 1 ] || {
  echo "too many arguments" >&2
  exit 2
}

stop() {
  echo "$*" >&2
  exit 1
}
is_set() { ! head -n 1 "$pub/$1.pub.pem" | grep -qx "NOT SET"; }
not_set() {
  printf '%s\n' "NOT SET" \
    "No signing key yet: such a build accepts any firmware, and the release workflow stops." \
    "The owner of the repository (or of a fork) runs tools/make_signing_keys.sh."
}
# The files in signing/ are readable for everybody, unlike everything else here.
publish() { # <pem text> <role>
  printf '%s\n' "$1" >"$pub/.$2.tmp"
  chmod 644 "$pub/.$2.tmp"
  mv "$pub/.$2.tmp" "$pub/$2.pub.pem"
}
# The first 8 digits of the SHA-256 of the public key: which private key belongs to it.
key_id() { printf '%s\n' "$1" | openssl pkey -pubin -outform DER | openssl dgst -sha256 | sed 's/.*= *//' | cut -c1-8; }

if [ "$mode" = none ]; then
  publish "$(not_set)" main
  publish "$(not_set)" spare
  echo "signing/ holds no keys now. Builds accept any firmware as an update."
  exit 0
fi

if [ "$mode" = first ]; then
  if is_set main || is_set spare; then
    stop "signing/ has keys already. Boards that are in use know them: replacing both would leave those
boards without updates. See --rotate and --new-spare. (A fork: run it with --none first.)"
  fi
else
  if ! is_set main || ! is_set spare; then stop "signing/ has no keys yet: run this without --$mode."; fi
fi

folder="${1:-$HOME/esp32-s3-adblock-keys}"
outside_git() { # <existing folder>
  if git -C "$1" rev-parse --git-dir >/dev/null 2>&1; then
    stop "$folder is inside a git repository. Choose a folder that is never committed or shared."
  fi
}
exists="$folder" # the part of the path that is there: nothing is created before this check
while [ ! -d "$exists" ]; do exists="$(dirname "$exists")"; done
outside_git "$exists"
mkdir -p "$folder"
folder="$(cd "$folder" && pwd -P)"
outside_git "$folder"

# Whatever stops this script before the end: say in which state things are, whatever $? is. The
# trap is taken away when signing/ is complete.
writing=""
new_files=()
on_exit() {
  trap '' INT TERM HUP # Ctrl-C twice must not cut this off
  if [ -n "$writing" ]; then
    echo "Stopped while writing signing/. Undo it with: git checkout signing" >&2
  else
    echo "signing/ is unchanged." >&2
  fi
  local f
  for f in ${new_files[@]+"${new_files[@]}"}; do
    if [ -e "$f" ]; then echo "This new file is then of no use and can be deleted: $f" >&2; fi
  done
}
trap on_exit EXIT
trap 'exit 130' INT TERM HUP

# Boards only know the keys of the releases they had. A key that was never in a release is
# unknown to all of them, for instance after rotating twice.
known_to_boards() { # <public key>
  local tag role
  tag="$(git -C "$root" tag -l 'v*' --sort=-v:refname 2>/dev/null | sed -n 1p)"
  if [ -z "$tag" ]; then
    echo "No release tags here, so nobody can tell which keys the boards know (git fetch --tags)."
    return 1
  fi
  # A release without keys: its boards check nothing.
  git -C "$root" cat-file -e "$tag:signing/main.pub.pem" 2>/dev/null || return 0
  if git -C "$root" show "$tag:signing/main.pub.pem" | sed -n 1p | grep -qx "NOT SET"; then return 0; fi
  for role in main spare; do
    if [ "$(git -C "$root" show "$tag:signing/$role.pub.pem")" = "$1" ]; then return 0; fi
  done
  echo "The spare in signing/ was not in the last release, $tag: its boards don't know that key and"
  echo "would refuse the next version. Did you rotate already? Then release that first."
  return 1
}

# Sets $made (public key) and $file. The private key is never on disk without a passphrase.
make_key() { # <what for>
  local private id
  private="$(openssl genpkey -algorithm EC -pkeyopt ec_paramgen_curve:P-256 -pkeyopt ec_param_enc:named_curve)"
  made="$(printf '%s\n' "$private" | openssl pkey -pubout)"
  id="$(key_id "$made")"
  file="$folder/firmware-signing-$id.key.pem"
  [ ! -e "$file" ] || stop "$file exists already."
  echo
  echo "The $1 key ($id): choose a passphrase of at least 5 random words and type it twice."
  new_files+=("$file")
  # More rounds make guessing slower. The openssl of macOS can't set them.
  if printf '%s\n' "$private" | openssl pkcs8 -topk8 -v2 aes-256-cbc -iter 2048 -passout pass:probe >/dev/null 2>&1; then
    printf '%s\n' "$private" | openssl pkcs8 -topk8 -v2 aes-256-cbc -iter 1000000 -out "$file" || made=""
  else
    printf '%s\n' "$private" | openssl pkcs8 -topk8 -v2 aes-256-cbc -out "$file" || made=""
  fi
  private=""
  if [ -z "$made" ]; then
    rm -f "$file"
    stop "openssl made no file: the two passphrases differ or are too short. Start again."
  fi
  chmod 600 "$file"
  # Some versions of openssl accept an empty one.
  if openssl pkcs8 -in "$file" -passin pass: -out /dev/null >/dev/null 2>&1 </dev/null; then
    rm -f "$file"
    stop "The passphrase was empty: the key would be open to everybody who gets the file. Start again."
  fi
  echo "Type it once more: this checks that the file can be opened again."
  same_key "$file" "$made" || {
    rm -f "$file"
    stop "The file can't be opened with this passphrase. Start again."
  }
}
same_key() { # <private key file> <public key>: asks for the passphrase
  [ "$(openssl pkey -in "$1" -pubout)" = "$2" ]
}

old_main="$(cat "$pub/main.pub.pem")"
old_spare="$(cat "$pub/spare.pub.pem")"
case "$mode" in
first)
  make_key main
  main="$made" main_file="$file"
  make_key spare
  spare="$made" spare_file="$file"
  ;;
rotate)
  main="$old_spare"
  main_file="$folder/firmware-signing-$(key_id "$main").key.pem"
  [ -f "$main_file" ] || stop "The private key of the spare is needed: put it back as
$main_file"
  if ! known_to_boards "$main"; then
    printf 'Go on all the same? Type "yes": '
    read -r answer || answer=""
    [ "$answer" = yes ] || stop "Stopped."
  fi
  echo "The spare key becomes the main key. Type its passphrase."
  same_key "$main_file" "$main" || stop "This file is not the spare key, or the passphrase is wrong."
  make_key "new spare"
  spare="$made" spare_file="$file"
  ;;
new-spare)
  main="$old_main" main_file=""
  make_key "new spare"
  spare="$made" spare_file="$file"
  ;;
esac
writing=1
publish "$main" main
publish "$spare" spare
python3 "$root/tools/firmware_signature.py" keys >/dev/null || stop "signing/ is not right."
trap - EXIT
writing=""

repo="$(git -C "$root" remote get-url origin 2>/dev/null | sed -n 's#^.*[:/]\([^/:]*/[^/]*\)$#\1#p' | sed 's/\.git$//')"
echo
echo "Done. signing/ has the public keys: commit both files."
# %q: the path as it must be typed, also with a space or an apostrophe.
if [ -n "$main_file" ]; then
  cat <<EOF

1. Give GitHub the main key. The environment "release-signing" must exist (repository settings,
   Environments: only tags v*, you as required reviewer). Then run this and type the passphrase:

   k=\$(openssl pkey -in $(printf %q "$main_file")) && printf '%s\\n' "\$k" | gh secret set FIRMWARE_SIGNING_KEY --env release-signing --repo ${repo:-<owner>/<repository>} || echo "The secret was NOT set."; unset k

2. Keep the main key's file and its passphrase in your password manager as well.
EOF
fi
cat <<EOF

The spare key is for the day when the main key is lost:
   $(printf %q "$spare_file")
   Copy it and its passphrase to two places that are not this computer and not GitHub (a USB
   stick in a drawer, a password manager), check that a copy opens, then delete it here:
   openssl pkey -in <copy> -noout && echo opens

If both keys are lost, nobody can sign updates for the boards in use any more: every owner then
has to install the next version by hand and confirm a warning.

If a key leaks (somebody else may have the file and the passphrase, or the secret): replace it at
once, main with --rotate, spare with --new-spare, and release a new version. Until a board has that
version, it also accepts what is signed with the leaked key.
EOF
